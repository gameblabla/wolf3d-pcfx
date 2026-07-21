/* wolf_video.c -- Wolf3D platform video/input backend for the NEC PC-FX.
 *
 * Adapted from doom-pcfx/platform/i_system_pcfx.c: same KING BG0 8bpp direct-
 * KRAM-write architecture and triple-buffer deferred presenter, but with the
 * RAINBOW/HuC6271 sky layer and all ADPCM/CD-DA sound code removed (this port
 * has no lower background layer to composite against KRAM's index-0 pixels,
 * and is silent for now -- audio is a separate task's responsibility, not
 * touched here).
 *
 * Screen geometry: the KING BG0 plane is 256x240 (128 KRAM-word columns x 240
 * rows), and Wolf3D's view (WV_VIEW_HEIGHT=208) + VDC HUD strip
 * (WV_HUD_HEIGHT=32) fill it EXACTLY -- unlike doom-pcfx's 240x160 image
 * letterboxed inside the plane, there is no centering margin here, so
 * KFB_X_WORDS/KFB_Y_ROWS are both 0 (see pcfx_kram.h).
 */

#include <stdint.h>

#include <pcfx/king.h>
#include <pcfx/tetsu.h>
#include <pcfx/contrlr.h>

#include "pcfx.h"
#include "pcfx_kram.h"
#include "pcfx_present.h"
#include "pcfx_weapon.h"
#include "pcfx_text.h"
#include "wolf_video.h"

/* TODO(asset-pipeline): src/generated/wolf_palette.h doesn't exist yet --
 * see wolf_video.h for the assumed contract (WOLF_PALETTE_COUNT,
 * wolf_palette_yuv[]). Included here so this file is otherwise build-ready. */
#include "wolf_palette.h"

/* -------------------------------------------------------------- KING layout */
#define KRAM_CG_UNIT     1024u               /* CG base granularity, in words   */

uint32_t g_pcfx_fb_base;         /* KRAM word address of the current back-buffer's (0,0), see pcfx_kram.h */

static int s_back_page    = 1;   /* buffer being drawn this frame (0..2)        */
static int s_display_buf  = 0;   /* buffer currently latched for display (0..2) */
static int s_pend_buf     = -1;  /* buffer awaiting its flip (deferred present) */

/* Static-screen (non-gameplay) presentation.
 *
 * The 3D renderer marks each gameplay frame by calling WV_BeginFrame(); every
 * other presenter (title/menu/loading/intermission/text -- all of which just
 * draw once and then spin in an input/blink wait-loop calling VW_UpdateScreen
 * repeatedly WITHOUT redrawing) never does. Rotating the display among three
 * KRAM buffers on those idle presents flips to buffers that don't hold the
 * static image -> visible flicker. Fix: while NOT in a gameplay frame, PIN to
 * a single buffer (no rotation) so the drawn image is always the one shown and
 * the same page is drawn into on the next partial redraw. s_gameplay_frame is
 * armed by WV_BeginFrame and consumed by WV_PresentFrame. */
static int s_gameplay_frame = 0; /* set by WV_BeginFrame for the current frame  */
static int s_static_active  = 0; /* currently pinned to one buffer (see above)  */

/* Nonzero while a flip is outstanding (pcfx_present.h contract). */
int g_pcfx_present_pend;

/* Point BG0 (and its sub layer) at the pixel data for framebuffer `page` (0..2).
 * CG base is in 1024-word units: 0/32/64. Buffer 2's base (word 0x10000) keeps
 * CG bit 17 clear, so the one programmed microprogram bank serves all three
 * buffers. */
static void king_set_display_page(int page)
{
    uint32_t cg = (uint32_t)page * (KFB_PAGE_WORDS / KRAM_CG_UNIT);
    king_set_bat_cg_addr(KING_BG0, 0, cg);
    king_set_bat_cg_addr(KING_BG0SUB, 0, cg);
    s_display_buf = page;
}

/* KRAM word base of the buffer currently on screen (see pcfx_kram.h). */
uint32_t pcfx_fb_display_base(void)
{
    return pcfx_fb_page_base(s_display_buf);
}

/* ------------------------------------------------- deferred presentation --
 * (call contract in platform/pcfx_present.h; ported from doom-pcfx's
 * i_system_pcfx.c minus the RAINBOW re-arm branch -- there is no sky here, so
 * every flip takes the "no sky to re-arm" path: spin to raster 240 (past the
 * VDCs' SATB latch point) before publishing the weapon/HUD uploads.) */
static void present_spin_to(unsigned raster)
{
    uint32_t spin = 0;
    while (pcfx_tetsu_raster_stable() < raster && spin++ < 200000u) { }
}

void pcfx_present_poll(void)
{
    if (!g_pcfx_present_pend)
        return;
    {
        unsigned r = pcfx_tetsu_raster_stable();
        /* Act only inside [208..258]: early enough that the SAT publish still
         * lands in this vblank, late enough to be tear-safe (BG0 rows
         * 208..239 sit behind the opaque VDC HUD tiles; everything >= 240 is
         * vblank). */
        if (r < 208u || r > 258u)
            return;
    }

    king_set_display_page(s_pend_buf);
    s_pend_buf = -1;
    g_pcfx_present_pend = 0;

    present_spin_to(240u);   /* past the VDCs' common SATB-latch boundary */

    pcfx_weapon_present();
    pcfx_text_flush();
}

void pcfx_present_flush(void)
{
    uint32_t spin = 0;
    while (g_pcfx_present_pend && spin++ < 4000000u)
        pcfx_present_poll();
}

/* -------------------------------------------------------------- palette ---- */
#define PAL_COUNT WOLF_PALETTE_COUNT
static int s_palette_fade = WV_PALETTE_FADE_FULL;

/* Linear per-channel fade of a Y8U4V4 word toward neutral black (0x0088),
 * same shape as doom-pcfx's fade_yuv -- generic Y/U/V interpolation, no
 * per-title reconversion needed since the source table is already baked. */
static uint16_t fade_yuv(uint16_t c, int level)
{
    if (level <= 0)
        return 0x0088;
    if (level >= WV_PALETTE_FADE_FULL)
        return c;

    int y = ((c >> 8) * level + 128) >> 8;
    int u = 8 + (((int)((c >> 4) & 15) - 8) * level) / WV_PALETTE_FADE_FULL;
    int v = 8 + (((int)(c & 15) - 8) * level) / WV_PALETTE_FADE_FULL;
    if (y < 1) y = 1;
    return (uint16_t)((y << 8) | (u << 4) | v);
}

static void upload_palette(void)
{
    for (int i = 0; i < PAL_COUNT; i++)
        tetsu_set_palette((uint16_t)i, fade_yuv(wolf_palette_yuv[i], s_palette_fade));
}

void WV_SetPaletteFade(int fade)
{
    if (fade < 0) fade = 0;
    if (fade > WV_PALETTE_FADE_FULL) fade = WV_PALETTE_FADE_FULL;
    s_palette_fade = fade;
    upload_palette();
}

/* Blocking step fade, one vsync per step (mirrors doom-pcfx's I_FadePalette_e32).
 * TODO: no video_wait_vsync()-equivalent exists in this port yet (doom-pcfx's
 * comes from pcfx_time.h/pcfx_support.c, not vendored here); spin on the raster
 * directly via pcfx_tetsu_raster_stable() until that's ported. */
static void wv_wait_vsync(void)
{
    /* Wait for the raster to leave, then re-enter, the vblank region so this
     * counts as "one field" even if called back-to-back. */
    uint32_t spin = 0;
    while (pcfx_tetsu_raster_stable() < 240u && spin++ < 400000u) { }
    spin = 0;
    while (pcfx_tetsu_raster_stable() >= 240u && spin++ < 400000u) { }
}

void WV_FadeTo(int target_fade, int steps)
{
    if (steps < 1) steps = 1;
    if (target_fade < 0) target_fade = 0;
    if (target_fade > WV_PALETTE_FADE_FULL) target_fade = WV_PALETTE_FADE_FULL;

    const int start = s_palette_fade;
    if (start == target_fade)
        return;

    for (int step = 1; step <= steps; step++) {
        wv_wait_vsync();
        s_palette_fade = start + ((target_fade - start) * step) / steps;
        upload_palette();
    }
}

/* -------------------------------------------------------------- init ------- */
static void king_video_init(void)
{
    king_init();
    tetsu_init();

    /* BG0 farthest-back and shown; BG1..3 hidden. Last arg (bgrot=1) sets the
     * KING affine/rotation master-enable bit (priority reg bit 0x1000) so the
     * BG0 affine matrix below actually transforms the plane. */
    king_set_bg_prio(KING_BGPRIO_0, KING_BGPRIO_HIDE, KING_BGPRIO_HIDE,
                          KING_BGPRIO_HIDE, 1);
    king_set_bg_mode(KING_BGMODE_256_PAL, 0, 0, 0); /* 8bpp BG0 */
    /* BG0 source is 512px wide x 256 tall; the affine matrix scales it 2:1
     * horizontally to the 256px display (maka_apple technique). */
    king_set_bg_size(KING_BG0, KING_BGSIZE_256, KING_BGSIZE_512,
                          KING_BGSIZE_256, KING_BGSIZE_512);
    king_set_scroll(KING_BG0, 0, 0);
    king_set_scroll(KING_BG0SUB, 0, 0);

    /* No RAINBOW/ADPCM in this port; everything stays on KRAM page 0. */
    king_set_kram_pages(0, 0, 0, 0);

    /* Microprogram: BG0 CG fetch (4 words, 8bpp linear) with the ROTATE opcode
     * so KING routes BG0 through the affine unit rather than plain scrolled
     * fetch. */
    static uint16_t microprog[16];
    for (int i = 0; i < 16; i++) microprog[i] = 0;
    microprog[0] = KING_CODE_ROTATE | KING_CODE_BG0_CG_0;
    microprog[1] = KING_CODE_ROTATE | KING_CODE_BG0_CG_1;
    microprog[2] = KING_CODE_ROTATE | KING_CODE_BG0_CG_2;
    microprog[3] = KING_CODE_ROTATE | KING_CODE_BG0_CG_3;
    king_disable_microprogram();
    king_write_microprogram(microprog, 0, 16);
    king_enable_microprogram();

    /* BG0 affine matrix (signed Q8): A=2.0 (0x0200) steps 2 source texels per
     * display dot -> horizontal 2:1 downscale sampling only even source columns;
     * D=1.0 (0x0100) keeps scanlines 1:1; B/C shear and the center offsets are
     * zero (pure axis-aligned scale, no rotation). Regs 0x38..0x3d. */
    king_reg16(0x38, 0x0200);   /* A */
    king_reg16(0x39, 0x0000);   /* B */
    king_reg16(0x3a, 0x0000);   /* C */
    king_reg16(0x3b, 0x0100);   /* D */
    king_reg16(0x3c, 0x0000);   /* center X */
    king_reg16(0x3d, 0x0000);   /* center Y */

    /* KING BG palette bank 0. */
    tetsu_set_king_palette(0, 0, 0, 0);

    /* 262 lines, 5 MHz dot clock (256px wide), 256-color BG0 shown. */
    tetsu_set_video_mode(TETSU_LINES_262, 0, TETSU_DOTCLOCK_5MHz,
                              TETSU_COLORS_256, TETSU_COLORS_16,
                              1, 0, 1, 0, 0, 0, 0);

    /* Clear all three framebuffers (words 0..0x17FFF) to index 0. The KRAM
     * write cursor auto-increments within a 0x20000-word half, so one run
     * covers them. */
    king_kram_write_addr(0);
    king_kram_fill(0, KFB_PAGE_WORDS * KFB_NUM_BUFS);

    /* Neutral-black VCE palette until the first real palette upload, so an
     * undefined power-up palette can't flash on real hardware. */
    for (int i = 0; i < 256; i++) tetsu_set_palette((uint16_t)i, 0x0088);

    king_set_display_page(0);
    s_back_page = 1;
    g_pcfx_fb_base = pcfx_fb_page_base(s_back_page);
}

void WV_Init(void)
{
    contrlr_pad_init(0);
    contrlr_pad_init(1);   /* port 2: PC-FX mouse, when a combo pack is plugged in */

    king_video_init();

    /* VDC weapon-sprite hardware MUST be initialised BEFORE the final tetsu
     * video-mode set below: vdc_init_5MHz zeroes the VDC display-timing
     * registers, and tetsu must be (re)programmed after that or the
     * composite output blanks (mirrors doom-pcfx's init order). */
    pcfx_weapon_init();    /* two-VDC 256-colour weapon sprites (over the scene) */
    pcfx_text_init();      /* two-VDC 256-colour BG font/HUD tiles (over the scene) */

    /* Layer order (high wins): VDC BG font+HUD tiles(7) > VDC weapon sprites(6)
     * > KING scene BG0(5). No RAINBOW in this port (priority 0 = unused/hidden).
     * bg_depth = spr_depth = 256 puts picture_mode in both-combine mode: both
     * VDCs combine into 8bpp BG font/HUD tiles (pcfx_text.c) AND 8bpp weapon
     * sprites (pcfx_weapon.c). */
    tetsu_set_priorities(7, 6, 5, 0, 0, 0, 0);
    tetsu_set_video_mode(TETSU_LINES_262, 0, TETSU_DOTCLOCK_5MHz,
                              TETSU_COLORS_256, TETSU_COLORS_256,
                              1, 1, 1, 0, 0, 0, 0);  /* bg7up + spr7up on, rainbow off */

    WV_SetPaletteFade(0);  /* start black; caller fades in explicitly via WV_FadeTo */
}

/* -------------------------------------------------------------- present ---- */
void WV_BeginFrame(void)
{
    /* Leaving a pinned static screen (menu/title/loading) for gameplay: move
     * the back page off-screen before the 3D renderer draws into it, so the
     * first gameplay frame isn't drawn straight onto the visible buffer. */
    if (s_static_active)
    {
        s_static_active = 0;
        s_back_page = (s_display_buf + 1) % 3;
        g_pcfx_fb_base = pcfx_fb_page_base(s_back_page);
    }
    s_gameplay_frame = 1;

    /* Cheap opportunistic poll: if the previous frame's flip is still pending
     * and the raster happens to already be in its window, service it now
     * instead of waiting for WV_PresentFrame to force it. Safe to call here
     * because nothing has opened a KRAM/VDC VRAM cursor run yet this frame. */
    pcfx_present_tick();
}

void WV_PresentFrame(void)
{
    const int page = s_back_page;      /* the page the renderer just drew into */

    /* Ensure the PREVIOUS flip already completed before reusing/naming a new
     * pending buffer -- bounded spin, costs nothing if it's long done. */
    pcfx_present_flush();

    /* Rebuild the VDC HUD/text tilemap for this frame: begin() clears it, then
     * pcfx_hud_frame() (re)places the in-game HUD strip if DrawHUD submitted one
     * this frame -- otherwise the HUD rows blank out, so the bar shows only
     * during gameplay. Done here (every present path, gameplay + menus) so it
     * runs after DrawHUD's submit and before the snapshot below. */
    pcfx_text_begin();
    pcfx_hud_frame();
    pcfx_text_stage();                 /* snapshot the finished VDC text tilemap */
    s_pend_buf = page;
    g_pcfx_present_pend = 1;

    if (s_gameplay_frame)
    {
        s_back_page = 3 - s_display_buf - page;   /* neither shown nor pending */
        s_static_active = 0;
    }
    else
    {
        /* Static screen: pin -- keep drawing into the very page we're about to
         * show, so idle re-presents (no redraw) never flip to a stale buffer. */
        s_back_page = page;
        s_static_active = 1;
    }
    g_pcfx_fb_base = pcfx_fb_page_base(s_back_page);
    s_gameplay_frame = 0;
}

/* -------------------------------------------------------------- input ------ */
unsigned WV_PollPad(void)
{
    uint32_t raw = contrlr_pad_read(0);
    unsigned m = 0;
    if (raw & JOY_UP)     m |= WV_PAD_UP;
    if (raw & JOY_DOWN)   m |= WV_PAD_DOWN;
    if (raw & JOY_LEFT)   m |= WV_PAD_LEFT;
    if (raw & JOY_RIGHT)  m |= WV_PAD_RIGHT;
    if (raw & JOY_II)     m |= WV_PAD_FIRE;         /* B */
    if (raw & JOY_I)      m |= WV_PAD_USE;          /* A */
    if (raw & JOY_IV)     m |= WV_PAD_STRAFE_LEFT;  /* X */
    if (raw & JOY_V)      m |= WV_PAD_STRAFE_RIGHT; /* Y */
    if (raw & JOY_III)    m |= WV_PAD_WEAPON_NEXT;  /* C */
    if (raw & JOY_VI)     m |= WV_PAD_WEAPON_PREV;  /* Z */
    if (raw & JOY_SELECT) m |= WV_PAD_RUN;
    if (raw & JOY_RUN)    m |= WV_PAD_MENU;
    return m;
}
