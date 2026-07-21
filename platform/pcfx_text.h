/* pcfx_text.h -- Wolf3D HUD/menu font drawn as HuC6270 VDC BACKGROUND TILES.
 *
 * Adapted from doom-pcfx/platform/pcfx_text.h/.c near-verbatim (the module is
 * genuinely engine-agnostic: it just owns a 32x30 tile grid overlaid on the
 * KING framebuffer by the two HuC6270 VDCs in 256-colour combined-BG mode --
 * the same nibble combine platform/pcfx_weapon.c uses for sprites). The tile
 * palette IS the KING scene palette (VCE 0..255), so text fades with the scene
 * for free.
 *
 * Differences from doom-pcfx's version: no dependency on Doom's w_wad.h/z_zone.h.
 * The HUD-strip PLAYPAL-nearest-opaque remap (build_remap in the .c) now takes
 * its RGB888 source via pcfx_text_set_hud_palette() instead of W_CacheLumpName;
 * the HUD shadow buffer is a plain static array instead of a Doom zone alloc.
 *
 * Cell grid: 32 cols x 30 rows (256x240 / 8) -- unchanged from doom-pcfx since
 * Wolf3D's 208-row view + 32-row HUD also totals 240 lines. Usage per frame:
 * begin() clears every cell, putc/puts place glyphs, present() flushes the
 * tilemap to the VDCs in vblank (called by the presenter after the weapon
 * flush). Consumes generated src/generated/pcfx_font.h (same symbol names as
 * doom-pcfx's tools/gen_pcfx_font.py output: pcfx_font_pat0/pat1/width,
 * PCFX_FONT_FIRST/COUNT/BLANK/NTILES/TILE_W/TILE_H/TILE_WORDS) so
 * tools/gen_wolf_font.py can reuse that generator's shape unmodified. */
#ifndef PCFX_TEXT_H
#define PCFX_TEXT_H

#define PCFX_TEXT_COLS 32
#define PCFX_TEXT_ROWS 30

#define PCFX_TEXT_HUD_ROWS 4                   /* bottom 4 cell rows = a 32px HUD band, FULL screen width (face+health
                                                 * bottom-left, ammo icon+count bottom-right -- see src/wl_agent.c
                                                 * DrawHUD) -- same 128-tile CG budget as the old 16-col x 8-row
                                                 * left-only block, reshaped to 32-col x 4-row full-width */

void pcfx_text_init(void);                     /* upload font CG, enable the BG layer  */
void pcfx_text_begin(void);                    /* clear all cells (blank tile)         */
void pcfx_text_putc(int col, int row, int ch); /* place one glyph                      */
void pcfx_text_puts(int col, int row, const char *s);
void pcfx_text_present(void);                  /* stage + flush (classic sync presenter)*/
void pcfx_text_stage(void);                    /* snapshot finished tilemap (present)   */
void pcfx_text_flush(void);                    /* stream staged snapshot to VDC VRAM    */

/* Status bar on the VDC layer. The engine composites the 256x32 bar (background +
 * digits + face + ammo/health icons) into a palette-indexed RAM strip; here it
 * becomes 128 BG tiles in the bottom 4 cell rows. hud_update re-uploads the tile CG
 * (call on a widget change); hud_place stamps the BAT cells for those rows (call every
 * frame the bar is visible, after pcfx_text_begin clears them). */
void pcfx_text_hud_update(const unsigned char *strip256x32);
void pcfx_text_hud_place(void);

/* In-game HUD strip: the engine composites a 256x32 palette-indexed strip (face
 * + ammo icon + ammo digits, index 0 = transparent) and submits it once per
 * gameplay frame; the presenter calls pcfx_hud_frame() every frame to upload +
 * place it (or leave it blank off gameplay). Runs on the VDC BG-tile layer, so
 * it composites transparently over the KING scene -- no framebuffer writes. */
/* Hand the composited 256x32 HUD strip to the VDC tile layer. `generation`
 * must change whenever the strip's CONTENT changes (and only then): the tile-CG
 * upload is skipped outright while it is unchanged -- see pcfx_text.c. */
void pcfx_hud_submit(const unsigned char *strip256x32, unsigned generation);
void pcfx_hud_frame(void);

/* RGB888 (256*3 bytes) source palette for the HUD-strip opaque-remap (every bar
 * pixel must have both VDC nibbles non-zero, see pcfx_text.c build_remap). Call
 * once the game's palette is known/loaded and again on any palette change;
 * cheap to call, the remap table is rebuilt lazily on the next hud_update. */
void pcfx_text_set_hud_palette(const unsigned char *rgb888_256x3);

/* Allocate the HUD shadow buffer now (boot) instead of on the first bar update, so it
 * cannot strand itself mid-heap and split any zone/arena's big free block. */
void pcfx_text_prealloc(void);

#endif
