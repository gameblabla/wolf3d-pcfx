// WL_DRAW.C

#include "wl_def.h"
#include "wl_cloudsky.h"
#include "wl_atmos.h"
#include "wl_shade.h"
#include "pcfx_kram.h"
#include "wolf_video.h"
#include "pcfx_weapon.h"
#include "pcfx_present.h"
#include "wl_cast_offs.h"

/*
=============================================================================

                               LOCAL CONSTANTS

=============================================================================
*/

#define ACTORSIZE       0x4000

/*
=============================================================================

                              GLOBAL VARIABLES

=============================================================================
*/

byte     *vbuf;

/* Floor color is a fixed palette index; ceiling varies per level (vgaCeiling[]
 * below). Both are now painted by the RAINBOW hardware layer, not KRAM
 * writes -- see CeilFloorPrepareFrame() and WV_RainbowSetCeiling(). */
static const byte s_floor_color = 0x19;

visobj_t vislist[MAXVISABLE];

int32_t    lasttimecount;
int32_t    frameon;
#ifdef WOLF_PCFX_FPS_ONSCREEN
boolean fpscounter = true;     /* hardware test builds: counter on from boot */
#else
boolean fpscounter;
#endif

int fps_frames=0, fps_time=0, fps=0;

#if defined(USE_FLOORCEILINGTEX) || defined(USE_CLOUDSKY)
int16_t *spanstart;
#endif

/* WOLF_COLHOT: forces these into one linker-placed, page-aligned BSS block
 * (platform/pcfx_hot.ld's .wolf_col_hot) instead of the toolchain's default
 * COMMON-symbol merging, which otherwise scatters them across the ~65 KB
 * generic .bss blob alongside spotvis/tilemap/actorat -- several thousand
 * bytes apart despite being read/written together on every WallRefresh
 * column. See bench/README.md's DRAM-data-page-penalty entry: the emulator's
 * page-penalty model shares ONE last-page tracker across ALL RAM traffic
 * (code refills AND every data load/store), so any two back-to-back accesses
 * landing on different 2 KiB pages cost +3 cyc apiece -- purely a placement
 * question, no correctness implication (unlike icache-set aliasing, DRAM
 * pages don't collide, they just cost more when far apart). */
#define WOLF_COLHOT __attribute__((section(".wolf_col_hot")))

/* WOLF_HOTFN(name) (c9): the renderer's per-column and per-post routines
 * (the cast: WallRefresh, Hit/Start handlers, door handlers; the post pass:
 * OpenPosts; the wall drawer: DrawPosts) each go in a section of their own,
 * .wolf_hot.<name>, which platform/pcfx_hot.ld places at a chosen address in
 * one 1 KB-aligned output section, together with the asm routines they call
 * (CalcHeight, ScalePost_*). Where each routine sits decides which others it
 * evicts from the V810's 1 KB direct-mapped instruction cache -- see the HOT
 * CODE LAYOUT comment there. (Until c8 this was three hand-built clusters,
 * WOLF_CASTHOT / WOLF_TRACEHOT / WOLF_OPENHOT / WOLF_DRAWHOT; git history has
 * their reasoning.) */
#define WOLF_HOTFN(n) __attribute__((section(".wolf_hot." #n)))

int16_t *wallheight WOLF_COLHOT;

//
// math tables
//
short *pixelangle WOLF_COLHOT;
int32_t finetangent[FINEANGLES/4] WOLF_COLHOT;
fixed sintable[ANGLES+ANGLES/4];
fixed *costable = sintable+(ANGLES/4);

//
// refresh variables
//
fixed   viewx,viewy;                    // the focal point
short   viewangle WOLF_COLHOT;
fixed   viewsin,viewcos;

void    TransformActor (objtype *ob);
void    BuildTables (void);
void    ClearScreen (void);
int     CalcRotate (objtype *ob);
void    DrawScaleds (void);

#ifdef USE_SKYWALLPARALLAX
void    ScaleSkyPost();
#endif

/* ---- DOS-style POST COALESCING (2026-07-22) --------------------------------
 * Restored from the original id Software DOS renderer (wolf3d/WOLFSRC/
 * WL_DRAW.C, HitVertWall/HitHorizWall/Hit*Door): consecutive screen columns
 * whose rays land on the SAME texture column of the SAME wall are merged into
 * ONE scaled post `width` columns wide, instead of re-running the whole
 * texture-mapping stepper per column. Wolf4SDL dropped this entirely and calls
 * ScalePost() once per column unconditionally, which is what this port
 * inherited.
 *
 * It matters enormously here. Instrumenting the movement benchmark (run-length
 * histogram weighted by wall height, i.e. by actual emitted words) showed only
 * 8% of the wall-drawing work lives in runs of length 1; 92% is in runs of
 * 2..5, with 3s and 4s dominating -- because the columns that cost the most are
 * exactly the tall, NEAR walls, and a near wall's 64 texture columns are spread
 * across hundreds of screen columns. ScalePost_Column was 58% of all RAM-code
 * cycles before this change.
 *
 * As in DOS, a merged column takes the run's first column's height verbatim
 * (`wallheight[pixx] = wallheight[pixx-1]`), so a wide post is a flat strip
 * rather than per-column perspective. That is the original game's own
 * behaviour and look; Wolf4SDL's per-column heights were the deviation. It
 * also means CalcHeight()'s DIV is skipped for merged columns, along with
 * ScalePost()'s setup, PM_GetPage() and the wallpic/texture selection.
 *
 * `lastside` distinguishes the four drawers so a vertical and a horizontal
 * face of the same tile never merge: 1 = vertical wall, 0 = horizontal wall,
 * 2 = door (doors key off tilehit alone, which is unique per door, exactly as
 * DOS does). -1 means "no post pending". Since the cast-then-draw split below,
 * "flushing" a post just means the next record is opened; nothing is drawn
 * until DrawPosts() runs after the cast loop. */

/* ---- DEFERRED POST LIST: CAST-THEN-DRAW (2026-07-22) -----------------------
 * The V810's icache is 1 KB, direct-mapped. The per-column cast chain
 * (WallRefresh's trace loop + Hit*Wall + CalcHeight, ~2.1 KB) and the per-post
 * draw chain (ScalePost + ScalePost_Build + ScalePost_Blast, 832 bytes) were
 * INTERLEAVED: Hit*Wall/Hit*Door called ScalePost() inline the moment a merged
 * run ended, so across 256 columns the two clusters evicted each other
 * continuously. That interleaving -- not the raw byte count -- is why the whole
 * ~3.5 KB looked simultaneously hot; earlier passes measured a "capacity
 * ceiling" and concluded no placement could help, which is true only while both
 * phases run at once.
 *
 * So they no longer run at once. During casting the Hit* handlers just APPEND a
 * record here (or widen the one they're extending); after WallRefresh has cast
 * all 256 columns, DrawPosts() walks the list and runs the unchanged
 * ScalePost -> Build -> Blast machinery over the whole batch. The draw phase's
 * 832 bytes then fit entirely in the icache and stay resident for the batch,
 * and the cast phase's working set drops to what the trace loop alone needs.
 *
 * The Start*Post handlers write straight into the record (the old
 * postx/postwidth/postsource globals are gone -- ScalePost() now takes the
 * record pointer, so DrawPosts() passes each record directly instead of
 * round-tripping three globals per post), the merge path (84% of columns) is
 * one increment through s_postend[-1], and the flush call vanishes from the
 * cast path entirely. wolf_scalepost.S is untouched.
 *
 * Where the draw phase's code sits (DrawPosts and the asm it calls) is chosen
 * in platform/pcfx_hot.ld -- see WOLF_HOTFN above and the HOT CODE LAYOUT
 * comment there. (Until c8 it was one 1 KB-aligned cluster, .wolf_draw_hot.)
 *
 * ORDERING: posts are appended in ascending pixx and drawn in list order, i.e.
 * left-to-right exactly as before, and still entirely before DrawScaleds().
 * Only the interleaving of KRAM writes WITHIN the wall pass changes; the final
 * frame contents are identical.
 *
 * LIFETIME: `source` is a texture-page pointer from PM_GetWallPage()/
 * PM_GetPage(), and must survive from cast time to draw time. It does: this
 * port has no demand paging behind those (see id_pm.h) -- PM_LoadLevelPages
 * fills the tables once and every page stays resident for the whole level, so
 * a pointer taken during casting is still valid at the end of the same frame. */
#ifdef USE_SKYWALLPARALLAX
/* postsourcesky is derived per-post from the texture offset, so it would have
 * to become a list field (or be recomputed in DrawPosts) before this can be
 * turned on. Not defined in this port -- see src/version.h. */
#error "USE_SKYWALLPARALLAX needs postsourcesky carried through the post list"
#endif

/* postrec_t itself lives in wl_def.h (ScalePost's public signature takes it).
 * Texture-page bucketing of the batch (drawing all posts of one VSWAP page
 * consecutively for DRAM page locality) was tried and measured DEAD -- no gain
 * on static, -0.4 fps on movement, the counting sort's fixed sweep is never
 * repaid -- see bench/README.md's cast-then-draw entry; the code is preserved
 * in bench/deferred-post-list.patch. Posts draw in append (screen) order.
 *
 * One entry per post; a frame can emit at most one per screen column. */
static postrec_t  s_postlist[WV_SCREEN_WIDTH];
postrec_t *s_postend;                   /* (c11: not static -- platform/wolf_hitwall.S
                                           opens posts) one past the last record; the post
                                           being widened is s_postend[-1]     */

/* ---- DEFERRED POST OPENING: the cast phase's own second pass ---------------
 * Same medicine as the cast-then-draw split above, applied one level deeper.
 *
 * Opening a post used to finish the job on the spot, inside the trace loop:
 * the vertwall[]/horizwall[]/DOORWALL selection and PM_GetWallPage(). That put
 * that table-walking code into the same 1 KB direct-mapped icache as the
 * ~1300-byte trace loop that runs on EVERY column, and the profile showed what
 * it cost: StartVertPost at CPI 5.60, i.e. mostly re-fetching itself, and 6.9M
 * of the cast phase's icache misses over the movement bench.
 *
 * Now an open only records what it hit (postrec_t's `u.open`, in the word the
 * resolved texture pointer will occupy) and OpenPosts() resolves the batch
 * afterwards, with the trace loop's code no longer resident. Doors resolve
 * inline and mark themselves POST_RESOLVED -- they are rare, and their page
 * choice depends on doorobjlist state the record does not carry.
 *
 * `wallheight[]` is filled by that same pass, per POST SPAN rather than per
 * column: the merge path's `wallheight[pixx] = wallheight[pixx-1]` existed only
 * because the height was known at open time. It is read by wl_scale.c's sprite
 * occlusion (which needs every column) and by the draw phase (which needs only
 * the post's own), so the post carries it in `height` and the span fill happens
 * once per post there. */

#ifdef USE_SKYWALLPARALLAX
byte    *postsourcesky;
#endif

//
// ray tracing variables
//
/* ONE block, ONE base register.
 *
 * These were nineteen independent file-scope objects. The V810 has no
 * PC-relative or short absolute addressing usable here (the toolchain's small
 * data area is unavailable: -fdata-sections makes gcc emit `.bss.NAME` rather
 * than `.sbss` for SDA-eligible objects, so gp-relative relocations no longer
 * resolve), so every single read or write of one of them cost a `movhi` (plus
 * often a `movea`) to rebuild its 32-bit address first. In WallRefresh alone
 * that was 101 address-materialization instructions -- about 400 of its 1550
 * bytes, in the function that misses the 1 KB direct-mapped icache more than
 * any other in the program.
 *
 * Gathered into one struct, gcc materializes the base once per function and
 * every access becomes a single `ld/st disp[base]`. The whole block also lands
 * in one 2 KiB DRAM page (.wolf_col_hot), so the DDA's read/write traffic stops
 * ping-ponging the shared last-page tracker between scattered .bss addresses.
 *
 * xintercept/yintercept are members 0 and 1 because platform/wolf_calcheight.S
 * reads them through the same base; WOLF_CAST_OFF_XINTERCEPT/_YINTERCEPT in
 * wl_cast_offs.h are what that file uses, and the static asserts below are what

 * g_cast itself is not static only because that asm names it; everything else
 * here is private to this file (verified:
 * no other translation unit references any of these names).
 *
 * The names below are #defined back to their original spellings, so the ray
 * caster reads exactly as it did. viewx/viewy/viewsin/viewcos deliberately stay
 * out: they are declared in wl_def.h and read across the engine, and `viewx` is
 * also an objtype member (ob->viewx), which a macro of that name would wreck. */
typedef struct {
    fixed    xintercept, yintercept;    /* offsets 0 and 4: see wl_cast_offs.h */
    fixed    xinttile, yinttile;
    longword xpartialup, xpartialdown, ypartialup, ypartialdown;
    int      pixx;
    int      lastside;
    int      lastintercept;
    int      lasttexture;
    word     tilehit;
    word     lasttilehit;
    word     texdelta;
    short    xtile, ytile;
    short    xtilestep, ytilestep;
    short    focaltx, focalty;
    short    midangle;
} __attribute__((aligned(4))) castvars_t;

castvars_t g_cast WOLF_COLHOT = { .lastside = -1 };

/* wolf_calcheight.S hard-codes these two offsets. */
typedef char wolf_cast_off_check[
    (__builtin_offsetof(castvars_t, xintercept) == WOLF_CAST_OFF_XINTERCEPT &&
     __builtin_offsetof(castvars_t, yintercept) == WOLF_CAST_OFF_YINTERCEPT)
    ? 1 : -1];
/* c11: platform/wolf_wallrefresh.S hard-codes the rest. */
typedef char wolf_cast_off_check2[
    (__builtin_offsetof(castvars_t, xinttile)     == WOLF_CAST_OFF_XINTTILE &&
     __builtin_offsetof(castvars_t, yinttile)     == WOLF_CAST_OFF_YINTTILE &&
     __builtin_offsetof(castvars_t, xpartialup)   == WOLF_CAST_OFF_XPARTIALUP &&
     __builtin_offsetof(castvars_t, xpartialdown) == WOLF_CAST_OFF_XPARTIALDOWN &&
     __builtin_offsetof(castvars_t, ypartialup)   == WOLF_CAST_OFF_YPARTIALUP &&
     __builtin_offsetof(castvars_t, ypartialdown) == WOLF_CAST_OFF_YPARTIALDOWN &&
     __builtin_offsetof(castvars_t, pixx)         == WOLF_CAST_OFF_PIXX &&
     __builtin_offsetof(castvars_t, lastside)     == WOLF_CAST_OFF_LASTSIDE &&
     __builtin_offsetof(castvars_t, lastintercept) == WOLF_CAST_OFF_LASTINTERCEPT &&
     __builtin_offsetof(castvars_t, lasttexture)  == WOLF_CAST_OFF_LASTTEXTURE &&
     __builtin_offsetof(castvars_t, lasttilehit)  == WOLF_CAST_OFF_LASTTILEHIT &&
     __builtin_offsetof(castvars_t, tilehit)      == WOLF_CAST_OFF_TILEHIT &&
     __builtin_offsetof(castvars_t, texdelta)     == WOLF_CAST_OFF_TEXDELTA &&
     __builtin_offsetof(castvars_t, xtile)        == WOLF_CAST_OFF_XTILE &&
     __builtin_offsetof(castvars_t, ytile)        == WOLF_CAST_OFF_YTILE &&
     __builtin_offsetof(castvars_t, xtilestep)    == WOLF_CAST_OFF_XTILESTEP &&
     __builtin_offsetof(castvars_t, ytilestep)    == WOLF_CAST_OFF_YTILESTEP &&
     __builtin_offsetof(castvars_t, focaltx)      == WOLF_CAST_OFF_FOCALTX &&
     __builtin_offsetof(castvars_t, focalty)      == WOLF_CAST_OFF_FOCALTY &&
     __builtin_offsetof(castvars_t, midangle)     == WOLF_CAST_OFF_MIDANGLE &&
     sizeof(((castvars_t *)0)->pixx) == 4 && sizeof(((castvars_t *)0)->tilehit) == 2 &&
     sizeof(((castvars_t *)0)->xtile) == 2 && sizeof(((castvars_t *)0)->midangle) == 2)
    ? 1 : -1];

#define xintercept    g_cast.xintercept
#define yintercept    g_cast.yintercept
#define xinttile      g_cast.xinttile
#define yinttile      g_cast.yinttile
#define xpartialup    g_cast.xpartialup
#define xpartialdown  g_cast.xpartialdown
#define ypartialup    g_cast.ypartialup
#define ypartialdown  g_cast.ypartialdown
#define pixx          g_cast.pixx
#define lastside      g_cast.lastside
#define lastintercept g_cast.lastintercept
#define lasttexture   g_cast.lasttexture
#define tilehit       g_cast.tilehit
#define lasttilehit   g_cast.lasttilehit
#define texdelta      g_cast.texdelta
#define xtile         g_cast.xtile
#define ytile         g_cast.ytile
#define xtilestep     g_cast.xtilestep
#define ytilestep     g_cast.ytilestep
#define focaltx       g_cast.focaltx
#define focalty       g_cast.focalty
#define midangle      g_cast.midangle

word    horizwall[MAXWALLTILES],vertwall[MAXWALLTILES];


/*
============================================================================

                           3 - D  DEFINITIONS

============================================================================
*/

/*
========================
=
= TransformActor
=
= Takes paramaters:
=   gx,gy               : globalx/globaly of point
=
= globals:
=   viewx,viewy         : point of view
=   viewcos,viewsin     : sin/cos of viewangle
=   scale               : conversion from global value to screen value
=
= sets:
=   screenx,transx,transy,screenheight: projected edge location and size
=
========================
*/


//
// transform actor
//
void TransformActor (objtype *ob)
{
    fixed gx,gy,gxt,gyt,nx,ny;

//
// translate point to view centered coordinates
//
    gx = ob->x-viewx;
    gy = ob->y-viewy;

//
// calculate newx
//
    gxt = FixedMul(gx,viewcos);
    gyt = FixedMul(gy,viewsin);
    nx = gxt-gyt-ACTORSIZE;         // fudge the shape forward a bit, because
                                    // the midpoint could put parts of the shape
                                    // into an adjacent wall

//
// calculate newy
//
    gxt = FixedMul(gx,viewsin);
    gyt = FixedMul(gy,viewcos);
    ny = gyt+gxt;

//
// calculate perspective ratio
//
    ob->transx = nx;

    if (nx<MINDIST)                 // too close, don't overflow the divide
    {
        ob->viewheight = 0;
        return;
    }

    ob->viewx = (word)(centerx + ny*scale/nx);

//
// calculate height (heightnumerator/(nx>>8))
//
    ob->viewheight = (word)(heightnumerator/(nx>>8));
}

//==========================================================================

/*
========================
=
= TransformTile
=
= Takes paramaters:
=   tx,ty               : tile the object is centered in
=
= globals:
=   viewx,viewy         : point of view
=   viewcos,viewsin     : sin/cos of viewangle
=   scale               : conversion from global value to screen value
=
= sets:
=   screenx,transx,transy,screenheight: projected edge location and size
=
= Returns true if the tile is withing getting distance
=
========================
*/

boolean TransformTile (int tx, int ty, short *dispx, short *dispheight)
{
    fixed gx,gy,gxt,gyt,nx,ny;

//
// translate point to view centered coordinates
//
    gx = ((int32_t)tx<<TILESHIFT)+0x8000-viewx;
    gy = ((int32_t)ty<<TILESHIFT)+0x8000-viewy;

//
// calculate newx
//
    gxt = FixedMul(gx,viewcos);
    gyt = FixedMul(gy,viewsin);
    nx = gxt-gyt-0x2000;            // 0x2000 is size of object

//
// calculate newy
//
    gxt = FixedMul(gx,viewsin);
    gyt = FixedMul(gy,viewcos);
    ny = gyt+gxt;


//
// calculate height / perspective ratio
//
    if (nx<MINDIST)                 // too close, don't overflow the divide
        *dispheight = 0;
    else
    {
        *dispx = (short)(centerx + ny*scale/nx);
        *dispheight = (short)(heightnumerator/(nx>>8));
    }

//
// see if it should be grabbed
//
    if (nx<TILEGLOBAL && ny>-TILEGLOBAL/2 && ny<TILEGLOBAL/2)
        return true;
    else
        return false;
}

//==========================================================================

/* platform/wolf_calcheight.S: hand-scheduled V810 asm for CalcHeight --
 * called once per rendered column (up to 256/frame) from WallRefresh's
 * ray-cast hit handlers below. gcc compiled this as a non-leaf function
 * (stack-spilling r28/r29/lp solely to survive two `jal FixedMul` calls);
 * the asm version inlines both FixedMul calls directly (no jal at all) and
 * is a true leaf, matching bit-for-bit the #else (non-BANDEDHOLOWALLS)
 * behavior below -- see that file's header comment for the full derivation.
 * BANDEDHOLOWALLS is not defined in this port (src/version.h), so that
 * branch was never compiled here; if it's ever enabled, this asm routine
 * must be extended (or bypassed) to match. */
int16_t CalcHeight (void);
/* Same, with the intercepts as arguments (c9): OpenPosts' entry -- see
 * DEFERRED POST HEIGHTS below. */
int16_t CalcHeightXY (fixed xi, fixed yi);

//==========================================================================

/* FixedMul, inlined at WallRefresh's two per-column call sites.
 *
 * Same instruction sequence as platform/wolf_fixedmul.S -- see that file for
 * why v810-gcc cannot derive it from the C source and what V810's MUL leaves
 * in r30 -- but emitted INTO the caller instead of jumped to.
 *
 * That matters far more than the jal/jmp pair it saves. `_FixedMul` lives in
 * plain .text, tens of KB away from the cast phase's code, so the two
 * calls a column made were two guaranteed misses in the 1 KB direct-mapped
 * icache each -- plus the eviction of whatever cast-loop lines share its sets.
 * A movement profile charged the leaf and its return bucket ~4.3% of ALL
 * cycles for ~390 calls a frame (~55 cycles a call for 13 instructions of
 * work). Inlining deletes the tenant from the cache instead of relocating it.
 *
 * The out-of-line _FixedMul stays for the cold callers (wl_scale.c, wl_agent.c,
 * wl_game.c, Setup3DView, TransformActor); duplicating this into those would
 * cost hot-cluster icache footprint for call sites that run a handful of times
 * a frame. */
static inline fixed WallFixedMul(fixed a, fixed b)
{
    fixed lo = a, hi, bias;

    __asm__ ("mul   %3, %0\n\t"          /* %0 = lo32(a*b); r30 = hi32(a*b) */
             "mov   r30, %1\n\t"
             "movhi 1, r0, %2\n\t"       /* 0x8000 is not an addi immediate:  */
             "addi  -0x8000, %2, %2\n\t" /* build it as 0x10000 - 0x8000      */
             "add   %2, %0\n\t"          /* rounding add; CY on carry-out     */
             "bnc   1f\n\t"
             "add   1, %1\n"              /* propagate into the high half      */
             "1:\n\t"
             "shr   16, %0\n\t"
             "shl   16, %1\n\t"
             "or    %1, %0"                /* bits [16:47] of the rounded product */
             : "+r"(lo), "=&r"(hi), "=&r"(bias)
             : "r"(b)
             : "r30", "cc");
    return lo;
}

//==========================================================================

/* platform/wolf_scalepost.S: hand-scheduled V810 asm for ScalePost's whole
 * hot column -- bottom zero-fill, wall-texel stepper, top zero-fill -- as a
 * single leaf routine (one call/return per column instead of three).
 *
 * Split into BUILD + BLAST for post coalescing (see `postwidth` above):
 * ScalePost_Build runs the stepper once and writes the finished column into a
 * RAM word buffer with st.h; ScalePost_Blast streams that buffer into KRAM
 * with out.h, once per screen column the post covers. A KRAM port write costs
 * ~8.3 cycles against ~3 for a RAM store, so building once and blasting N
 * times is far cheaper than N stepper passes for N >= 2 -- which is where 92%
 * of the wall-drawing work lives. */
/* 2026-10 (c8): the stepper is now table-driven (see WALL ROW TABLES below):
 * emits the post's own pair words, nwords = (botrow>>1)-(toprow>>1)+1 of
 * them, cursor pre-seeked to pair botrow>>1 with increment -1, each word also
 * stored to dst for Blast. No bottom/top zero fill -- see ScalePost_DrawCached.
 * (The Wolf4SDL ywcount/yd stepper it replaces, ScalePost_Build/BuildSpan,
 * now runs once per wall height, in ScalePost_BuildSlow.) */
extern void ScalePost_BuildTab(const byte *tab, int nwords, const byte *src,
                               uint16_t *dst);   /* dst NULL: KRAM only */
extern void ScalePost_Blast(const uint16_t *src, int nwords);

/* One rendered column, in emission order. viewheight/2 words (120 at
 * viewheight 240); 4-byte aligned and a multiple of 4 words long, both
 * required by ScalePost_Blast's ld.w-based 4-deep unroll. */
static uint16_t s_postbuf[WV_SCREEN_HEIGHT / 2] __attribute__((aligned(4)));

/* Whole-column reuse for the three physical KRAM framebuffer pages. Unlike
 * the discarded per-word shadow experiment (which paid a RAM compare and
 * fragmented KRAM reseek for every block), this is one exact semantic key per
 * screen column: immutable texture-column pointer + projected wall height.
 * A matching key means ScalePost would reproduce the same complete 208-pixel
 * wall/floor/ceiling column already present on that physical page.
 *
 * Sprites are composited afterward and therefore mark every column they touch;
 * those columns are forced through the wall drawer when the page rotates back
 * in, erasing the old sprite before current sprites are drawn.
 *
 * PC-FX layout note: the four pieces of per-column state used to be four
 * separate arrays, so testing one column touched four unrelated DRAM pages and
 * paid the V810's +3 cycle page-change penalty on (nearly) every one of them,
 * 256 columns a frame. They are now ONE naturally-aligned 8-byte record per
 * (page, column): the whole test is two ld.w from the same record -- one DRAM
 * page, and the second word is already open. `stamp` packs the projected wall
 * height with the valid/sprite-dirty flags so the compare is a single word
 * equality against WALLCACHE_STAMP(height):
 *   bit0   = valid            (0 while invalid  -> never equals a stamp)
 *   bit1   = sprite dirty     (set              -> never equals a stamp)
 *   31..16 = height           (differs          -> never equals a stamp)
 * exactly reproducing the old
 *   dirty || !valid || source != src || height != h
 * test, with no reachable false match. */
/* (v810-gcc defaults structs to byte alignment and then open-codes every
 * member access as four ld.b/st.b plus shifts -- confirmed by objdump. The
 * explicit aligned(4) is what makes these single ld.w/st.w.) */
/* SPAN CLEARING (2026-10). A redrawn column used to be rewritten in full:
 * viewheight/2 pair words, of which the wall post is typically a third and
 * the rest is zero fill over pairs that were already zero. The KING KRAM
 * port is the console's bottleneck (an out.h costs ~8 cycles against ~3 for
 * a RAM store, and the emulator charges almost nothing for either, which is
 * why this shows on hardware and not under pcfxemu/Mednafen). So the stamp
 * now also remembers WHICH pair words of the column are non-zero on that
 * physical page, and a redraw zeroes only the pairs the previous contents
 * covered that the new post does not, then writes the post's own pairs
 * (ScalePost_BuildSpan / Blast with the span's count).
 *
 *   stamp bit 0       valid
 *         bit 1       sprite dirty (a sprite was overlaid; forces a redraw)
 *         bits 2..8   first non-zero pair word of the column (top)
 *         bits 9..15  last non-zero pair word (bottom)
 *         bits 16..31 projected wall height, as before
 * Pair word k holds rows 2k (high byte) and 2k+1 (low byte); k = 0 is the
 * top of the view; 7 bits cover viewheight/2 = 104 pairs. A fresh post
 * stores its own [toprow>>1, botrow>>1]; WallCacheMarkSpriteColumn widens
 * the range to include the sprite's clipped rows as the sprite drawer
 * touches the column. An invalid entry (bit 0 clear: never drawn, or the
 * cache was invalidated) means the whole column. WALLCACHE_EXT_EMPTY
 * (first > last) marks a column holding no pixels at all.
 *
 * The equality test is unchanged in spirit: for an identical post the
 * first/last pair words are the same function of height and centery, so
 * the whole-word compare against WALLCACHE_STAMP(h, first, last) still
 * matches exactly when it used to, and a dirty column never matches.
 *
 * A range that is too small would leave stale pixels -- the frame-hash
 * comparison against the full-rewrite renderer (notes with this change) is
 * what guards that; a range that is too large only costs writes. The record
 * stays 8 bytes: RAM is full (safe_malloc failed with a 16-byte record). */
/* (wallcache_ent_t and the WALLCACHE_* stamp macros live in wl_def.h since
 * c8: ScaleShape marks sprite columns inline -- see WallCacheLivePage.) */

static wallcache_ent_t s_wallcache[KFB_NUM_BUFS][WV_SCREEN_WIDTH];

static unsigned WallCachePage(void)
{
    return pcfx_fb_page_index(g_pcfx_fb_base);
}

/* ---------------------------------------------------------------------------
 * STATIC-FRAME WORK (2026-10). On the console a frame with the camera still
 * and nothing in view measured ~25 ms (the cast of 256 rays plus logic), and
 * the same still frame with one dead guard in view ~45 ms (its sprite and the
 * wall columns under it are rebuilt every frame). Both are removable without
 * changing a pixel:
 *
 *  1. CAST REUSE. The ray cast depends only on the view position/angle, the
 *     door positions and the pushwall state. When none of those changed since
 *     the previous frame, the previous frame's post list, wallheight[] and
 *     spotvis[] are exactly what the cast would produce again, so the trace
 *     loop and OpenPosts are skipped and DrawPosts runs on the kept list.
 *
 *  2. SPRITE COLUMN REUSE. A sprite column's pixels depend only on the shape,
 *     the shape column and the projected height. Each physical page remembers
 *     what sprite composition each screen column held when it was last shown
 *     (s_sprite.prev). Before DrawPosts, the frame's visible sprites are run
 *     through the same column loop as ScaleShape to produce this frame's
 *     composition per column (s_sprite.cur); a column whose composition is
 *     identical, whose wall post is identical, and that nothing else redraws
 *     this frame, is left alone by both DrawPosts and the sprite drawer. A
 *     column with two or more sprites on it is marked "multi" and always
 *     redrawn, so composition order never matters. The key is the exact
 *     (shape, column, height) triple, not a hash: no false matches.
 *
 * RAM: 3.7 KB separate the heap from the stack in this build, so these
 * tables (4.5 KB) are carved from the tail of id_vl.c's debug/automap scratch
 * plane (screenBuffer, 60 KB, used only by wl_debug.c's automap/shape viewer,
 * which presents through the static-screen path and therefore passes through
 * WallCacheInvalidate(), which resets everything here). Move them to their own
 * storage if that buffer ever goes away. */
typedef struct {
    uint32_t prev[KFB_NUM_BUFS][WV_SCREEN_WIDTH]; /* composition when the page was last shown */
    uint32_t cur[WV_SCREEN_WIDTH];                 /* composition this frame             */
    byte     keep[WV_SCREEN_WIDTH];                /* 1: column may be left as it is     */
    byte     order[MAXVISABLE];                    /* vislist indices, far to near       */
    byte     taken[MAXVISABLE];                    /* selection scratch                  */
} __attribute__((aligned(4))) spritecache_t;       /* c8: else v810-gcc byte-accesses every
                                                      member (cur[]/prev[] as four ld.b) */

#define SPRITECACHE_BYTES  ((sizeof(spritecache_t) + 15u) & ~15u)

/* platform/wolf_memclear.S: hand-scheduled V810 word-store zero-fill,
 * replacing gcc/libc's generic (byte-loop) memset for recurring per-frame
 * clears (spotvis, the sprite composition row) -- see that file's header
 * comment for the profiler evidence (~4.65% of a field's cycle budget under
 * BENCH=1 for spotvis alone). dst word-aligned. */
extern void mem_zero_words_fast(void *dst, int nwords);

spritecache_t *s_sprite;               /* set up by SpriteCacheInit(); (c11: not static --
                                          platform/wolf_hitwall.S finds s_icpt from it) */
static int            s_cast_reuse;    /* this frame reuses the previous cast  */
#ifdef WOLF_PCFX_DIAG
static int            s_diag_nowalls;  /* MODE 2: skip DrawPosts (measurement) */
#endif
static int            s_sprite_n;      /* visible sprites this frame          */

int SpriteColumnKept(int x)
{
    return s_sprite->keep[x];
}

/* For ScaleShape (wl_scale.c), once per sprite: this frame's keep[] row and
 * this frame's page of the wall cache, so its per-column keep test and
 * sprite-range marking (WallCacheMarkSpriteColumn's body) run inline. */
const byte *SpriteKeepRow(void)
{
    return s_sprite->keep;
}

wallcache_ent_t *WallCacheLivePage(void)
{
    return s_wallcache[WallCachePage()];
}

/* ---------------------------------------------------------------------------
 * WALL ROW TABLES (2026-10, c8). Which texel lands on which screen row of a
 * wall post is a function of the post's projected height alone: ScalePost
 * derives ywcount, yd, toprow, botrow and the tall-post clip from
 * h8 = height >> 3 and the frame constants viewheight/centery, and only the
 * texture column (src) differs from post to post. The per-row ywcount/yd
 * stepper therefore produced the same row -> texel walk for every post of a
 * given h8, on every frame, and it was the single biggest cost in the game
 * (59% of all instructions while turning in place, ~18% in combat).
 *
 * So the walk is now worked out once per h8 (ScalePost_BuildSlow, the original
 * stepper run with texel INDICES instead of texels) and kept; drawing a
 * post is a table walk (ScalePost_BuildTab in platform/wolf_scalepost.S):
 * per pair word, load the two indices, load the two texels, pack, store.
 * Same words in the same order as before.
 *
 * Table for one h8, emission (bottom-up) order, 4-byte aligned:
 *   [0] texel index of a lone EVEN bottom row (botrow even: its odd partner
 *       below is outside the post, i.e. 0), or 0xFF;
 *   [1] texel index of a lone ODD top row (toprow odd: even partner above
 *       is outside the post), or 0xFF;
 *   [2,3] padding;
 *   [4..] one (odd row, even row) index pair per whole pair word, padded
 *       to a multiple of 4 bytes (BuildTab reads two pairs per ld.w).
 * Up to h8 = centery a table covers the whole post (2*h8 rows), above that
 * the whole view, so all 255 tables together are 47,820 bytes at this
 * port's full-screen view (viewheight 240, centery 120; room for 49,152).
 * A height past 255 (none in play: walls top out at h8 254) gets its table
 * built and used once without being kept.
 *
 * RAM: no BSS. The tables sit in the scratch plane (screenBuffer, see the
 * sprite-cache comment above) between the sprite row tables at its head
 * (wl_scale.c, < WALLTAB_PLANE_OFS bytes) and this file's sprite cache at its
 * tail. They are built lazily, so nothing is spent on heights that never
 * appear, and dropped by WallCacheInvalidate() (every static screen, level
 * load) and whenever viewheight/centery differ from the ones they were built
 * for (checked at the top of every 3D frame, SpriteCacheInit). */
#define WALLTAB_MAXH       255
#define WALLTAB_DATA       (48u * 1024u)
#define WALLTAB_PLANE_OFS  512u            /* wl_scale.c's sprite rows live below */
#define WALLTAB_SCRATCH    (WALLTAB_DATA + 2u * 1024u)   /* data[] + one-off space */

typedef struct {
    const byte *ptr[WALLTAB_MAXH + 1];     /* NULL: not built yet               */
    int         vh, cy;                    /* frame constants they were built for */
    uint32_t    used;                      /* bytes of data[] handed out        */
    byte        data[WALLTAB_SCRATCH];     /* kept tables, then one-off space   */
} __attribute__((aligned(4))) walltab_t;   /* else v810-gcc byte-accesses members */

static walltab_t *s_walltab;           /* set up by SpriteCacheInit()         */

/* ---------------------------------------------------------------------------
 * DEFERRED POST HEIGHTS (2026-10, c9). A post's projected height (CalcHeight:
 * two multiplies and a DIV on the hit point's intercepts) used to be worked
 * out the moment the trace loop opened the post, in Start*Post / Hit*Door.
 * That put CalcHeight's code into the trace loop's working set, which is
 * already about twice the V810's 1 KB direct-mapped icache, on the same cache
 * sets as HitVertWall/HitHorizWall and part of WallRefresh's own column
 * setup: pcfxemu charged it ~4,000 icache misses a frame while turning, more
 * than the instructions it ran, plus what it evicted.
 *
 * Now the trace loop only records the two intercepts, per post, here (indexed
 * by the post's first column, which is unique per post), and OpenPosts --
 * the pass that already resolves every post after the trace loop, with its
 * own cache sets -- calls CalcHeightXY on them. Same arithmetic on the same
 * values, so the same heights; nothing reads a post's height before
 * OpenPosts (the merge path only widens the post), and CalcHeight has no
 * side effects. 2 KB, in the scratch plane below the sprite cache (no BSS);
 * written and read within one frame's cast, so nothing has to survive there. */
typedef struct {
    fixed x, y;                            /* xintercept, yintercept at the hit */
} __attribute__((aligned(4))) posticpt_t;  /* else v810-gcc byte-accesses both */

#define POSTICPT_BYTES  (WV_SCREEN_WIDTH * sizeof(posticpt_t))

/* Directly below the sprite cache (s_sprite is 16-byte aligned, the array is
 * a multiple of 16 bytes). A macro rather than a pointer of its own: one more
 * word of BSS moves the end of RAM, which this build cannot spare. */
#define s_icpt ((posticpt_t *)((uintptr_t)s_sprite - POSTICPT_BYTES))

/* Every post records its hit point this way; OpenPosts reads it back. */
#define POST_RECORD_ICPT()                                                     \
    do {                                                                       \
        posticpt_t *const ic_ = s_icpt + pixx;                                 \
        ic_->x = xintercept;                                                   \
        ic_->y = yintercept;                                                   \
    } while (0)

/* Head (sprite rows), wall tables, post intercepts and tail (sprite cache)
 * must all fit the plane, with the alignment slack each takes. (Negative-array
 * idiom.) */
typedef char wolf_scratch_plane_holds_the_tables[
    (WALLTAB_PLANE_OFS + sizeof(walltab_t) + 16u + SPRITECACHE_BYTES + 32u
     + POSTICPT_BYTES <= KFB_ROW_WORDS * WV_SCREEN_HEIGHT) ? 1 : -1];

static void SpriteCacheInit(void)
{
    if (!s_sprite)
    {
        /* The scratch plane is a plain byte array with no alignment guarantee
         * (it links at an odd address in this build); the tables are words. */
        uintptr_t tail = (uintptr_t)(screenBuffer + KFB_ROW_WORDS * WV_SCREEN_HEIGHT) - SPRITECACHE_BYTES - 16u;
        uintptr_t head = (uintptr_t)screenBuffer + WALLTAB_PLANE_OFS;
        s_sprite  = (spritecache_t *)((tail + 15u) & ~(uintptr_t)15u);
        s_walltab = (walltab_t *)((head + 15u) & ~(uintptr_t)15u);
        s_walltab->vh = -1;
    }
    /* Called at the top of every 3D frame: drop the wall row tables if they
     * were built for another view, or invalidated (vh = -1). */
    if (s_walltab->vh != viewheight || s_walltab->cy != centery)
    {
        memset(s_walltab->ptr, 0, sizeof(s_walltab->ptr));
        s_walltab->used = 0;
        s_walltab->vh = viewheight;
        s_walltab->cy = centery;
    }
}

/* Cast key of the previous frame; a changed key means the cast must run. */
static struct {
    fixed    viewx, viewy;
    int      viewangle;
    uint32_t doors;
    uint32_t pwall;
    int      valid;
} s_castkey;

void WallCacheInvalidate(void)
{
    memset(s_wallcache, 0, sizeof(s_wallcache));
    s_castkey.valid = 0;
    SpriteCacheInit();
    memset(s_sprite->prev, 0, sizeof(s_sprite->prev));
    s_walltab->vh = -1;    /* scratch plane may have been drawn on: rebuild */
}

/* Returns nonzero when the view geometry is identical to the previous frame's,
 * so the cast can be skipped. Updates the key either way. */
static int CastUnchanged(void)
{
    uint32_t doors = 0, pwall;
    int      i, same;

    for (i = 0; i < doornum; i++)
        doors += (uint32_t)doorobjlist[i].position * (uint32_t)(i + 1);
    pwall = ((uint32_t)pwallstate << 16) ^ ((uint32_t)pwallpos << 8) ^ ((uint32_t)pwallx << 24)
          ^ ((uint32_t)pwally << 2) ^ pwalldir;

    same = s_castkey.valid && s_castkey.viewx == viewx && s_castkey.viewy == viewy
        && s_castkey.viewangle == viewangle && s_castkey.doors == doors && s_castkey.pwall == pwall;

    s_castkey.viewx = viewx;  s_castkey.viewy = viewy;  s_castkey.viewangle = viewangle;
    s_castkey.doors = doors;  s_castkey.pwall = pwall;  s_castkey.valid = 1;
    return same;
}

/* Called once per screen column a sprite draws into, with the sprite's
 * UNCLIPPED row range [toprow, botrow] (ScaleLine clips to the view; the
 * range is clipped the same way here). Sets the sprite-dirty bit exactly as
 * before and widens the entry's non-zero pair range to cover the sprite. */
void WallCacheMarkSpriteColumn(int x, int toprow, int botrow)
{
    wallcache_ent_t *ent;
    uint32_t st;
    unsigned first, last;

    if ((unsigned)x >= WV_SCREEN_WIDTH)
        return;
    if (toprow < 0) toprow = 0;
    if (botrow > viewheight - 1) botrow = viewheight - 1;
    if (botrow < toprow)
        return;                       /* entirely off the view: nothing drawn */

    ent = &s_wallcache[WallCachePage()][x];
    st  = ent->stamp;
    if (st & 1u)                      /* known contents: widen the range */
    {
        first = (unsigned)toprow >> 1;
        last  = (unsigned)botrow >> 1;
        if (WALLCACHE_EXT_FIRST(st) < first) first = WALLCACHE_EXT_FIRST(st);
        if (WALLCACHE_EXT_LAST(st)  > last)  last  = WALLCACHE_EXT_LAST(st);
        st = (st & ~0xfffcu) | (last << 9) | (first << 2);
    }                                 /* unknown stays unknown (whole column) */
    ent->stamp = st | WALLCACHE_DIRTY_BIT;
}

#ifdef WALLCACHE_VERIFY
volatile uint32_t g_wallcache_verify_fail;

static void WallCacheVerifyColumn(int x, int botrow, int toprow,
                                  int ywcount, int yd, const byte *texptr,
                                  int remaining)
{
    uint16_t expected[WV_SCREEN_HEIGHT / 2];
    int y;

    memset(expected, 0, sizeof(expected));
    for (y = botrow; y >= toprow && remaining > 0; y--)
    {
        unsigned col = *texptr;

        if (y & 1)
            expected[(unsigned)y >> 1] |= (uint16_t)col;
        else
            expected[(unsigned)y >> 1] |= (uint16_t)(col << 8);

        ywcount -= TEXTURESIZE / 2;
        if (ywcount <= 0)
        {
            do
            {
                ywcount += yd;
                texptr--;
                remaining--;
            }
            while (ywcount <= 0);
        }
    }

    for (y = 0; y < viewheight / 2; y++)
    {
        uint16_t actual = FB_read_pair_at(g_pcfx_fb_base + FB_XOFFSET(x)
                                           + (unsigned)y);
        if (actual != expected[y])
            g_wallcache_verify_fail++;
    }
}
#endif

#ifdef USE_SHADING
/* Bottom-clip closed form for a post taller than the view (see ScalePost's
 * comment for the derivation). Deliberately OUT of line and out of the hot
 * section: it is one DIV/MUL sequence per post that reaches the floor of the
 * view, while every byte it would otherwise add sits inside the draw phase's
 * 1 KB icache budget, which the per-column loop next to it needs far more.
 * Returns the two updated values packed as (ywcount << 16) | (uint16_t)yw --
 * ywcount is always in (0, yd] here and yw is a small signed count, so both
 * survive the halfword split (a struct return would cost a hidden pointer and
 * a stack slot, which is what this packing exists to avoid). */
static __attribute__((noinline)) uint32_t ScalePostClipTall(int ywcount, int yd,
                                                            int n)
{
    int t = n * (TEXTURESIZE/2) - ywcount;
    int d = (t >= 0) ? (t / yd + 1) : 0;

    ywcount += yd * d - n * (TEXTURESIZE/2);
    return ((uint32_t)ywcount << 16) | (uint32_t)((TEXTURESIZE - 1 - d) & 0xffffu);
}
#endif

/* Out-of-line part of a post's first column, for a height that has no row
 * table yet: build it -- the Wolf4SDL ywcount/yd stepper, run with texel
 * INDICES instead of texels, from the post's true bottom row (rows below
 * the view are stepped through and not recorded, which is what the
 * tall-post clip did in closed form) -- keep it, and draw the post with it.
 * The texture cannot run out inside the visible rows: j rows above the
 * post's true bottom the stepper has taken floor(32j/h8) steps, at most 63
 * below the top row (j <= 2*h8-1). Format: see WALL ROW TABLES.
 *
 * Heights past WALLTAB_MAXH, a full table area, a view other than the one
 * the tables are for (the debug shape viewer's) and WALLTAB_FORCE_REF test
 * builds get the same walk built into the free space after the kept
 * tables and used once, not kept. */
/* (c11: not static -- platform/wolf_drawposts.S calls it.) */
void ScalePost_BuildSlow(int h8, int nwords, const byte *src, uint16_t *dst,
                         int vh, int cy);
__attribute__((noinline)) void ScalePost_BuildSlow(int h8, int nwords,
                                                   const byte *src, uint16_t *dst,
                                                   int vh, int cy)
{
    walltab_t *const t = s_walltab;
    byte *const d = t->data + t->used;
    const int toprow = (cy - h8 < 0) ? 0 : cy - h8;
    const int botrow = (cy + h8 - 1 >= vh) ? vh - 1 : cy + h8 - 1;
    const unsigned bytes = (4u + (unsigned)(botrow - toprow + 1)
                            - !(botrow & 1) - (toprow & 1) + 3u) & ~3u;
    int keep = (h8 <= WALLTAB_MAXH && vh == t->vh && cy == t->cy
                && t->used + bytes <= WALLTAB_DATA);
    int row, ywcount = h8, yw = TEXTURESIZE - 1;
    byte *p = d + 4;

#ifdef WALLTAB_FORCE_REF
    keep = 0;
#endif
    if (t->used + bytes > WALLTAB_SCRATCH)
        return;                           /* > 2 KB of rows: no such view     */
    d[0] = d[1] = 0xFF;
    d[2] = d[3] = 0;
    for (row = cy + h8 - 1; row >= toprow; row--)
    {
        if (row <= botrow)
        {
            if (row == botrow && !(row & 1))
                d[0] = (byte)yw;          /* lone even bottom row             */
            else if (row == toprow && (row & 1))
                d[1] = (byte)yw;          /* lone odd top row                 */
            else
                *p++ = (byte)yw;          /* odd row, even row, odd row, ...  */
        }
        ywcount -= TEXTURESIZE / 2;
        while (ywcount <= 0)
        {
            ywcount += h8;
            yw--;
        }
    }
    if (keep)
    {
        t->ptr[h8] = d;
        t->used += bytes;
    }
    ScalePost_BuildTab(d, nwords, src, dst);
}

#ifdef WALLCACHE_VERIFY
/* Stepper state at the bottom visible row, for WallCacheVerifyColumn. */
static void WallVerifyStart(int h8, int vh, int cy, int *botrow, int *toprow,
                            int *ywcount, int *yw)
{
    int row;

    *ywcount = h8;
    *yw = TEXTURESIZE - 1;
    *toprow = (cy - h8 < 0) ? 0 : cy - h8;
    *botrow = cy + h8 - 1;
    for (row = *botrow; row >= vh; row--)
    {
        *ywcount -= TEXTURESIZE / 2;
        while (*ywcount <= 0)
        {
            *ywcount += h8;
            (*yw)--;
        }
    }
    if (*botrow >= vh)
        *botrow = vh - 1;
}
#endif

/* c9: ScalePost_ClearOld is now asm (platform/wolf_scalepost.S) -- see the
 * comment there; platform/pcfx_hot.ld places it with the rest of the draw
 * phase. The C below is the function it replaces, word for word the same
 * KRAM writes, kept as the reference. It is not built: -DWOLF_CLEAROLD_C
 * compiles it, but its 302 bytes in .text push .text past the 1 KB step at
 * 0x31400, the end of RAM moves up 2 KB and the game no longer reaches
 * gameplay (see pcfx_hot.ld). */
#ifdef WOLF_CLEAROLD_C
/* Inlined into DrawPosts (via ScalePost) -- see DrawPosts' header comment for
 * why the whole draw phase is one function in one <= 1 KB hot section. */
/* Zero pair words [first, last] of the column whose pair 0 is at `col0`.
 * One cursor seek plus the words; pairs go through the 32-bit window (two
 * KRAM words per store), a last odd word through the port. */
static inline __attribute__((always_inline)) void ScalePost_ZeroPairs(
    uint32_t col0, unsigned first, unsigned last)
{
    volatile uint32_t *const win = (volatile uint32_t *)0xBC000000u;
    int n = (int)(last - first) + 1;

    FB_at(col0 + last, -1);
    for (; n >= 2; n -= 2)
        *win = 0;
    if (n > 0)
        FB_put(0);
}

/* Span clearing, the per-redrawn-column part that is NOT the post itself:
 * zero the pair words this physical column held before (from its old stamp)
 * that the new post will not cover. Out of line and OUT of .wolf_draw_hot
 * on purpose: it is one call per redrawn column, and keeping it in the hot
 * cluster blew the draw phase's 1 KB icache budget (platform/pcfx_hot.ld).
 * Only columns that actually changed get here. */
static __attribute__((noinline)) void ScalePost_ClearOld(uint32_t oldstamp,
                                                          uint32_t col0,
                                                          uint32_t newstamp,
                                                          unsigned lastpair)
{
    const unsigned nfirst = WALLCACHE_EXT_FIRST(newstamp);
    const unsigned nlast  = WALLCACHE_EXT_LAST(newstamp);
    unsigned ofirst, olast;

    if (!(oldstamp & 1u))
    {
        ofirst = 0;                      /* never drawn / invalidated:  */
        olast  = lastpair;               /* assume the whole column     */
    }
    else
    {
        ofirst = WALLCACHE_EXT_FIRST(oldstamp);
        olast  = WALLCACHE_EXT_LAST(oldstamp);
        if (ofirst > olast)
            return;                      /* held nothing */
    }
    if (nfirst > nlast)                           /* new post is empty */
    {
        ScalePost_ZeroPairs(col0, ofirst, olast);
        return;
    }
    if (olast > nlast)                            /* below the post */
        ScalePost_ZeroPairs(col0, (ofirst > nlast + 1u) ? ofirst : nlast + 1u, olast);
    if (ofirst < nfirst)                          /* above the post */
        ScalePost_ZeroPairs(col0, ofirst, (olast < nfirst - 1u) ? olast : nfirst - 1u);
}
#else
extern void ScalePost_ClearOld(uint32_t oldstamp, uint32_t col0,
                               uint32_t newstamp, unsigned lastpair);
#endif

static inline __attribute__((always_inline)) void ScalePost_DrawCached(
    wallcache_ent_t *pagecache, uint32_t fbbase,
    int px, int pw, const byte *src, int16_t height,
    int botrow, int toprow, int h8, int row, int cy, int use_tab)
{
    const unsigned lastpair = (unsigned)row >> 1;      /* row = viewheight-1 */
    wallcache_ent_t *ent = pagecache + px;
    uint32_t col0 = fbbase + FB_XOFFSET(px);           /* pair word 0 of px  */
    /* The post's own pair range. A degenerate post (botrow < toprow, from a
     * height under 8) draws nothing: everything the column held is zeroed
     * and the entry remembers it as empty. */
    const int      empty  = (botrow < toprow);
    const unsigned nfirst = empty ? WALLCACHE_EXT_EMPTY_FIRST : ((unsigned)toprow >> 1);
    const unsigned nlast  = empty ? WALLCACHE_EXT_EMPTY_LAST  : ((unsigned)botrow >> 1);
    const uint32_t stamp  = WALLCACHE_STAMP(height, nfirst, nlast);
    const int      nwords = (int)(nlast - nfirst) + 1;
    byte *const    keep   = s_sprite->keep;
    int built = 0;
    int i;

    for (i = 0; i < pw; i++, ent++, col0 += KFB_ROW_WORDS)
    {
        int changed = (ent->source != src) | (ent->stamp != stamp);

#ifdef WALLCACHE_DISABLE
        changed = 1;       /* correctness A/B: same 30 Hz pacing, redraw all */
#endif

        if (!changed)
        {
#ifdef WALLCACHE_VERIFY
            if (!empty)
            {
                int vb, vt, ywcount, yw;
                WallVerifyStart(h8, row + 1, cy, &vb, &vt, &ywcount, &yw);
                WallCacheVerifyColumn(px + i, vb, vt, ywcount, h8,
                                      src + yw, yw + 1);
            }
            else
                WallCacheVerifyColumn(px + i, botrow, toprow, 0, 100, src, 0);
#endif
            continue;
        }

        /* A sprite column whose sprite composition is unchanged this frame
         * (keep[] from SpriteSigPass) over an unchanged wall post (same
         * texture, same height; the stamp's range and dirty bits differ by
         * design) already holds the right pixels: leave it, and leave its
         * stamp, so the sprite drawer skips it too. */
        if ((ent->stamp & WALLCACHE_DIRTY_BIT) && keep[px + i]
            && ent->source == src && !((ent->stamp ^ stamp) & 0xFFFF0001u))
            continue;
        keep[px + i] = 0;             /* redrawn: the sprite must be drawn again */

        /* Zero what the previous contents covered outside the new post,
         * then stamp the entry (also clears the sprite bit). */
        ScalePost_ClearOld(ent->stamp, col0, stamp, lastpair);
        ent->source = src;
        ent->stamp  = stamp;
        if (empty)
            continue;

        /* The post itself: pairs nlast down to nfirst, nothing else. */
        FB_at(col0 + nlast, -1);
        if (!built)
        {
            /* The row table for this height, when there is one (see WALL
             * ROW TABLES); anything else goes out of line. */
            const byte *tab = (use_tab && (unsigned)h8 <= WALLTAB_MAXH)
                            ? s_walltab->ptr[h8] : NULL;
#ifdef WALLTAB_FORCE_REF
            tab = NULL;
#endif
            /* A one-column post is never replayed: skip the RAM copy. */
            uint16_t *const dst = (pw > 1) ? s_postbuf : NULL;
            if (tab)
                ScalePost_BuildTab(tab, nwords, src, dst);
            else
                ScalePost_BuildSlow(h8, nwords, src, dst, row + 1, cy);
            built = 1;
        }
        else
        {
            ScalePost_Blast(s_postbuf, nwords);
        }
    }
}

/*
===================
=
= ScalePost
=
===================
*/

/* PC-FX: writes straight to KRAM through FB_at/FB_put pair words instead of
 * a linear vbuf[] pointer (see id_vl.c / pcfx_kram.h -- no CPU framebuffer). The
 * texture-mapped stretch math (ywcount/yd/yw stepping) is untouched from
 * Wolf4SDL; only the pixel-store sink and the linear-offset bookkeeping
 * (which was just "row*bufferPitch+postx" arithmetic) changed to explicit
 * row tracking, since FB_at wants a KRAM word address, not a byte offset
 * into a buffer that no longer exists. Writes walk bottom row -> top row,
 * same order as the original (yendoffs counting down).
 */
/* PC-FX: this column's ceiling/floor rows (whatever the wall post doesn't
 * itself cover) used to come from a prior full-screen VGAClearScreen() pass,
 * then from this function's own single-seek fill of the actual floor/ceiling
 * COLORS (see git history) -- either way a KING KRAM register OUT per pixel
 * (no CPU framebuffer -- see pcfx_kram.h), unavoidable every frame since the
 * wall span (and so which rows even ARE floor/ceiling) changes every frame a
 * column's ray distance changes. What IS avoidable is computing/loading which
 * color: floor/ceiling are now a RAINBOW hardware layer composited behind
 * KING BG0 (see WV_RainbowSetCeiling()/rainbow_rearm() in platform/
 * wolf_video.c) that's shown wherever a KRAM pixel is left at palette index
 * 0. So this seek fills those rows with the compile-time constant 0 instead
 * of a level-dependent color (no memory load, no dependency on which level's
 * ceiling color is active) -- same single KRAM seek, same pixel count as
 * before, just a cheaper source value.
 *
 * (KingClear() -- see below -- is NOT called from here / per-frame: this
 * loop already writes every row of every column exactly once each frame, so
 * a full-view clear on top of it would make every wall-covered pixel cost
 * TWO KRAM writes again, exactly the double-write 1173732 fixed. KingClear()
 * is only needed once, to reset a fresh/previously-static buffer before this
 * loop starts touching it every frame -- see SetupGameLevel().) */
static inline __attribute__((always_inline)) void ScalePostInline (
    const postrec_t *post, wallcache_ent_t *pagecache, uint32_t fbbase,
    int vh, int cy, int use_tab)
{
    int ywcount, yw, yd;
    int toprow, botrow, row;
    byte col;
    uint32_t addr;
    const int   px  = post->x;          /* record fields once, into registers */
    const byte *src = post->u.source;

#ifdef USE_SKYWALLPARALLAX
    if (tilehit == 16)
    {
        ScaleSkyPost();
        return;
    }
#endif

#ifdef USE_SHADING
    byte *curshades = shadetable[GetShade(wallheight[px])];
#endif

    ywcount = yd = post->height >> 3;
    if(yd <= 0) yd = 100;

    toprow = cy - ywcount;
    if (toprow < 0) toprow = 0;

    botrow = cy + ywcount - 1;
#ifdef USE_SHADING
    yw=TEXTURESIZE-1;

    /* Clip the post's bottom to the view, i.e. skip the texels that fall below
     * it. Wolf4SDL walks this ONE SCREEN ROW AT A TIME:
     *
     *     while (botrow >= viewheight) {
     *         ywcount -= TEXTURESIZE/2;
     *         while (ywcount <= 0) { ywcount += yd; yw--; }
     *         botrow--;
     *     }
     *
     * The row count it walks is pure off-screen overdraw, and it grows without
     * bound as the player approaches a wall: wallheight maxes out around 2036
     * (heightnumerator / (MINDIST>>8)), giving ywcount 254, botrow 373 and 134
     * iterations of that loop -- for every post, every frame, before a single
     * pixel is drawn. A profile put ScalePost at 4.2% of all RAM-code cycles
     * with essentially all of it here.
     *
     * Closed form. With n = botrow - (viewheight-1) iterations, each doing
     * ywcount -= 32 and then adding yd until positive, the final state is
     *     ywcount = ywcount0 - 32n + yd*d,   yw = 63 - d
     * where d is the SMALLEST count making it positive:
     *     d = (32n >= ywcount0) ? (32n - ywcount0)/yd + 1 : 0
     * The running per-iteration d equals this final d because the requirement
     * 32k - ywcount0 is monotone in k, so no intermediate step can demand a
     * larger d than the last one does. One DIV replaces the whole loop. yw is
     * allowed to go negative exactly as before -- ScalePost_Build takes
     * `remaining` (yw+1) and handles the <= 0 case. */
    if (botrow >= vh)
    {
        uint32_t r = ScalePostClipTall(ywcount, yd, botrow - (vh - 1));

        ywcount = (int32_t)r >> 16;
        yw      = (int16_t)(uint16_t)r;
        botrow  = vh - 1;
    }
    /* Unchanged stretch math from the original; the pixel sink is the
     * packed-pair KRAM layout (see pcfx_kram.h): one word per TWO rows,
     * walked bottom-up, with the segment's odd-row edges merged against
     * the existing word via FB_read_pair_at (VGAClearScreen already
     * painted every row, so partner bytes hold real ceiling/floor pixels
     * that must survive). */
    if(yw < 0) return;

    col = curshades[src[yw]];
    row = botrow;
    {
        unsigned pend = 0;   /* low (odd-row) byte of the word being built  */
        int low_open = 0;    /* nonzero while that low byte awaits its pair */

        addr = g_pcfx_fb_base + FB_XOFFSET(px) + ((unsigned)row >> 1);
        if (!(row & 1))
        {
            /* Bottom edge on an EVEN row: the odd partner BELOW it in the
             * same word isn't ours (VGAClearScreen's floor) -- preload it
             * so the first write preserves it. */
            pend = FB_read_pair_at(addr) & 0xFFu;
            low_open = 1;
        }
        FB_at(addr, -1);

        /* Same write-then-step-then-decrement order as the original
         * per-pixel loop; only the write is now a pair-word emit. After
         * any exit, the cursor points at the word of the still-open low
         * byte (writes are what advance it). */
        while (row >= toprow)
        {
            if (row & 1)
            {
                pend = col;                 /* open a fresh word's low byte */
                low_open = 1;
            }
            else
            {
                FB_put((unsigned short)(((unsigned)col << 8) | pend));
                low_open = 0;
            }
            ywcount -= TEXTURESIZE/2;
            if(ywcount <= 0)
            {
                do
                {
                    ywcount += yd;
                    yw--;
                }
                while(ywcount <= 0);
                if(yw < 0) break;
                col = curshades[src[yw]];
            }
            row--;
        }

        /* Top edge left an odd row's low byte open: its EVEN partner above
         * (VGAClearScreen's ceiling) isn't ours -- merge and close. On both
         * exit paths (row odd and un-decremented after a texture-exhausted
         * break, or row even after the final decrement) the open word is
         * row>>1, which is where the cursor already sits. */
        if (low_open)
        {
            uint16_t old = FB_read_pair_at(g_pcfx_fb_base + FB_XOFFSET(px)
                                           + ((unsigned)row >> 1));
            FB_put((unsigned short)((old & 0xFF00u) | (pend & 0xFFu)));
        }
    }
#else
    /* 2026-10 (c8): no per-post stepper state any more. The tall-post clip
     * (ScalePostClipTall, a DIV per post that reached the floor of the view)
     * and ywcount/yw were only there to start the stepper at the bottom
     * visible row; the row table for this height (see WALL ROW TABLES)
     * carries the whole walk, so only the rows are needed: clip the bottom
     * to the view and draw. ywcount here is h8 = height >> 3.
     *
     * The column is written as the post's own pair words only, bottom to
     * top (cursor at pair botrow>>1, increment -1), on the columns whose
     * cached contents differ; ScalePost_DrawCached zeroes whatever the
     * column held outside the post. */
    (void)yd; (void)yw; (void)col; (void)addr;
    if (botrow >= vh)
        botrow = vh - 1;
    row = vh - 1;
    ScalePost_DrawCached(pagecache, fbbase, px, post->width, src, post->height,
                         botrow, toprow, ywcount, row, cy, use_tab);
#endif
}

/*
===================
=
= DrawPosts
=
= Draw phase of WallRefresh's cast-then-draw split (see postrec_t above).
= Walks the frame's record list and paints each record.
= noinline is LOAD-BEARING, not style -- as a static single-caller function
= gcc otherwise inlines this straight back into WallRefresh, putting the draw
= loop back inside the cast function and defeating the split (measured: that
= alone cost 7 static presents).
=
= The list walk, ScalePost's per-post setup and ScalePost_DrawCached's
= per-column wall-cache loop are ONE function (both are
= always_inline). They used to be three: DrawPosts and ScalePost_DrawCached sat
= in plain .text while only ScalePost/Build/Blast were pinned, and their
= link-time addresses happened to alias the pinned cluster's low sets -- a
= movement profile charged ScalePost 3250 and ScalePost_DrawCached 3413 icache
= misses PER FRAME (CPI 4.13 and 3.76) for code that runs back-to-back on every
= post. Merging them removes two call/return pairs and a ten-argument
= marshalling sequence as well. (c9: placed by platform/pcfx_hot.ld's HOT
= CODE LAYOUT, no longer in a 1 KB cluster of its own.)
=
===================
*/
/* 2026-10 (c11): the loops below are now platform/wolf_drawposts.S, which
 * keeps their state in registers instead of reloading it from the stack on
 * every post and redrawn column (see the comment there). This function only
 * gathers the per-frame constants for it. The C version stays as the
 * reference, built with -DWOLF_DRAWPOSTS_C. */
typedef struct {
    const postrec_t   *end;            /*  0 */
    wallcache_ent_t   *pagecache;      /*  4 */
    uint32_t           fbbase;         /*  8 */
    byte              *keep;           /* 12 */
    int                vhm1;           /* 16 */
    int                cy;             /* 20 */
    const byte *const *walltab;        /* 24 */
    uint16_t          *postbuf;        /* 28 */
} __attribute__((aligned(4))) dp_frame_t;
extern void DrawPosts_Loop(const postrec_t *p, const dp_frame_t *f);

#ifndef WOLF_DRAWPOSTS_C
static __attribute__((noinline)) void WOLF_HOTFN(DrawPosts) DrawPosts (void)
{
    dp_frame_t f;

    f.end       = s_postend;
    f.pagecache = s_wallcache[WallCachePage()];
    f.fbbase    = g_pcfx_fb_base;
    f.keep      = s_sprite->keep;
    f.vhm1      = viewheight - 1;
    f.cy        = centery;
    f.walltab   = s_walltab->ptr;
    f.postbuf   = s_postbuf;
    DrawPosts_Loop(s_postlist, &f);
}
#else
static __attribute__((noinline)) void WOLF_HOTFN(DrawPosts) DrawPosts (void)
{
    const postrec_t *p   = s_postlist;
    const postrec_t *end = s_postend;

    /* Per-FRAME constants, read once into registers instead of once per post.
     * Each is a file-scope object the V810 can only reach through a movhi/movea
     * address build (no small-data area here -- see g_cast's comment), and gcc
     * has to assume the Build/Blast calls inside the loop could have written
     * any of them, so it rebuilt and reloaded all of them on every post. The
     * physical KRAM page (hence which wall-cache plane is live) cannot change
     * under this loop either: g_pcfx_fb_base is written only by WV_BeginFrame /
     * WV_PresentFrame, never by the mid-render present poll below. */
    wallcache_ent_t *const pagecache = s_wallcache[WallCachePage()];
    const uint32_t   fbbase = g_pcfx_fb_base;
    const int        vh     = viewheight;
    const int        cy     = centery;

    for ( ; p != end; p++)
    {
        /* Valid poll site: ScalePost re-seeks its own KRAM cursor, and the
         * previous post closed its run (same contract as the cast loop's
         * per-column tick -- see pcfx_present.h). */
        pcfx_present_tick_column((unsigned)p->x);

        ScalePostInline (p, pagecache, fbbase, vh, cy, 1);
    }
}
#endif

/* Out-of-line copy for the debug shape viewer (src/wl_debug.c's ShapeTest, a
 * dev-only key handler): it paints one post at a time outside the frame loop,
 * so it must not pull the inline body into the hot section's byte budget. */
void ScalePost (const postrec_t *post)
{
    /* use_tab 0: every post goes through ScalePost_BuildSlow, which keeps
     * this copy small and builds one-off tables for the viewer's oversized
     * view instead of keeping them. */
    SpriteCacheInit();
    ScalePostInline (post, s_wallcache[WallCachePage()], g_pcfx_fb_base,
                     viewheight, centery, 0);
}

#ifdef USE_SKYWALLPARALLAX
/* PC-FX: see ScalePost's comment -- same pair-word column walk under the
 * PACKED layout (one out.h per two rows, odd-row edges merged against the
 * partner byte already in KRAM via FB_read_pair_at), math otherwise
 * unchanged. Same descending write-then-step emitter shape as ScalePost's
 * USE_SHADING branch above. */
void ScaleSkyPost (void)
{
    int ywcount, texoffs;
    int midy, y, botrow, skyheight;
    uint32_t addr;
    unsigned pend = 0;
    int low_open = 0;

    skyheight = viewheight;
    ywcount = wallheight[postx] >> 3;

    midy = (viewheight / 2) - 1;

    botrow = midy + (ywcount * 2) - 1;

    if (botrow >= viewheight)
        botrow = viewheight - 1;

    if (botrow < midy)
        return;

    int curang = pixelangle[postx] + midangle;
    if(curang < 0)
        curang += FINEANGLES;
    else if(curang >= FINEANGLES)
        curang -= FINEANGLES;
    int xtex = curang * USE_SKYWALLPARALLAX * TEXTURESIZE / FINEANGLES;
    texoffs = TEXTUREMASK - ((xtex & (TEXTURESIZE - 1)) << TEXTURESHIFT);

    y = botrow;
    addr = g_pcfx_fb_base + FB_XOFFSET(postx) + ((unsigned)y >> 1);
    if (!(y & 1))
    {
        /* Bottom edge on an EVEN row: preserve the foreign odd byte below. */
        pend = FB_read_pair_at(addr) & 0xFFu;
        low_open = 1;
    }
    FB_at(addr, -1);
    while(y >= midy)
    {
        unsigned col = postsourcesky[texoffs + (y * TEXTURESIZE) / skyheight];
        if (y & 1)
        {
            pend = col;
            low_open = 1;
        }
        else
        {
            FB_put((unsigned short)((col << 8) | pend));
            low_open = 0;
        }
        y--;
    }
    if (low_open)
    {
        /* Top edge left an odd row's low byte open: merge the foreign even
         * partner above it. The open word is y>>1 (y is even here), where
         * the cursor already sits. */
        uint16_t old = FB_read_pair_at(g_pcfx_fb_base + FB_XOFFSET(postx)
                                       + ((unsigned)y >> 1));
        FB_put((unsigned short)((old & 0xFF00u) | (pend & 0xFFu)));
    }
}
#endif

/*
====================
=
= HitVertWall
=
= tilehit bit 7 is 0, because it's not a door tile
= if bit 6 is 1 and the adjacent tile is a door tile, use door side pic
=
====================
*/

/* 2026-10 (c11): HitVertWall / HitHorizWall, with StartVertPost /
 * StartHorizPost inlined, are now platform/wolf_hitwall.S (see the comment
 * there). The C versions stay as the reference, built with -DWOLF_HITWALL_C. */
void HitVertWall (fixed xi, fixed yi, int xt, unsigned th);
void HitHorizWall (fixed xi, fixed yi, int yt, unsigned th);
#ifdef WOLF_HITWALL_C
/* Open a new vertical post. Split out of HitVertWall, and noinline, so the
 * path HitVertWall takes on a MERGE -- which is 84% of columns once posts are
 * coalesced -- is a short straight line instead of sharing a 552-byte function
 * with the wallpic/PM_GetPage tail. The V810's icache is 1 KB direct-mapped and
 * the per-column chain is several KB, so what matters is how many bytes each
 * column actually touches: a profile charged HitVertWall 11.1M icache misses
 * at CPI 5.87, i.e. nearly every fetch missing. */
static __attribute__((noinline)) void WOLF_HOTFN(StartVertPost) StartVertPost (int texture)
{
    postrec_t *p;

    lastside = 1;
    lastintercept = xtile;
    lasttilehit = tilehit;
    lasttexture = texture;

    p = s_postend++;
    p->x = (int16_t)pixx;
    p->width = 1;
    POST_RECORD_ICPT();                 /* height: OpenPosts (c9) */

    /* Record; OpenPosts() finishes it. The adjacent-door test is the one thing
     * here that needs trace state (xtile/xtilestep/yinttile), so it stays --
     * as a single tilemap bit, not the wallpic choice it feeds. */
    p->u.open.hit = tilehit;
    p->u.open.tex = (int16_t)texture;
    p->flags = (tilemap[xtile - xtilestep][yinttile] & BIT_DOOR)
               ? POST_ADJDOOR : 0u;
}

/* The trace loop steps its state in registers (see CAST_SYNC): the four values
 * this needs arrive as arguments rather than through g_cast, so the MERGE path
 * -- the common one, where the ray lands on the same texture column as the
 * previous screen column -- touches memory only for the merge key itself. Only
 * the open path pays to publish, since StartVertPost and CalcHeight read the
 * block. */
void WOLF_HOTFN(HitVertWall) HitVertWall (fixed xi, fixed yi, int xt, unsigned th)
{
    int texture;

    texture = ((yi - texdelta) >> FIXED2TEXSHIFT) & TEXTUREMASK;

    if (xtilestep == -1)
    {
        texture = TEXTUREMASK - texture;
        xi += TILEGLOBAL;
    }

    if (lastside == 1 && lastintercept == xt && lasttilehit == th
        && lasttexture == texture)
    {
        /* same texture column of the same wall face -- widen the pending post
         * (wallheight[] for the widened columns is filled by OpenPosts) */
        s_postend[-1].width++;
        return;
    }

    xintercept = xi;
    yintercept = yi;
    xtile      = (short)xt;
    tilehit    = (word)th;
    StartVertPost (texture);
}


/*
====================
=
= HitHorizWall
=
= tilehit bit 7 is 0, because it's not a door tile
= if bit 6 is 1 and the adjacent tile is a door tile, use door side pic
=
====================
*/

/* Open a new horizontal post -- see StartVertPost. */
static __attribute__((noinline)) void WOLF_HOTFN(StartHorizPost) StartHorizPost (int texture)
{
    postrec_t *p;

    lastside = 0;
    lastintercept = ytile;
    lasttilehit = tilehit;
    lasttexture = texture;

    p = s_postend++;
    p->x = (int16_t)pixx;
    p->width = 1;
    POST_RECORD_ICPT();                 /* height: OpenPosts (c9) */

    p->u.open.hit = tilehit;
    p->u.open.tex = (int16_t)texture;
    p->flags = POST_HORIZ
               | ((tilemap[xinttile][ytile - ytilestep] & BIT_DOOR)
                  ? POST_ADJDOOR : 0u);
}

/* See HitVertWall for why the state arrives in registers. */
void WOLF_HOTFN(HitHorizWall) HitHorizWall (fixed xi, fixed yi, int yt, unsigned th)
{
    int texture;

    texture = ((xi - texdelta) >> FIXED2TEXSHIFT) & TEXTUREMASK;

    if (ytilestep == -1)
        yi += TILEGLOBAL;
    else
        texture = TEXTUREMASK - texture;

    if (lastside == 0 && lastintercept == yt && lasttilehit == th
        && lasttexture == texture)
    {
        s_postend[-1].width++;
        return;
    }

    xintercept = xi;
    yintercept = yi;
    ytile      = (short)yt;
    tilehit    = (word)th;
    StartHorizPost (texture);
}
#endif

//==========================================================================

/*
====================
=
= HitHorizDoor
=
====================
*/

void WOLF_HOTFN(HitHorizDoor) HitHorizDoor (void)
{
    int doorpage;
    int doornum;
    int texture;
    postrec_t *p;

    doornum = tilehit & ~BIT_DOOR;
    texture = ((xintercept - doorobjlist[doornum].position) >> FIXED2TEXSHIFT) & TEXTUREMASK;

    if (lastside == 2 && lasttilehit == tilehit && lasttexture == texture)
    {
        s_postend[-1].width++;
        return;
    }

    lastside = 2;
    lasttilehit = tilehit;
    lasttexture = texture;

    p = s_postend++;
    p->x = (int16_t)pixx;
    p->width = 1;
    POST_RECORD_ICPT();                 /* height: OpenPosts (c9) */

    switch (doorobjlist[doornum].lock)
    {
        case dr_normal:
            doorpage = DOORWALL;
            break;

        case dr_lock1:
        case dr_lock2:
        case dr_lock3:
        case dr_lock4:
            doorpage = DOORWALL + 6;
            break;

        case dr_elevator:
            doorpage = DOORWALL + 4;
            break;
    }

    p->flags = POST_RESOLVED;
    p->u.source = PM_GetPage(doorpage) + texture;
}

//==========================================================================

/*
====================
=
= HitVertDoor
=
====================
*/

void WOLF_HOTFN(HitVertDoor) HitVertDoor (void)
{
    int doorpage;
    int doornum;
    int texture;
    postrec_t *p;

    doornum = tilehit & ~BIT_DOOR;
    texture = ((yintercept - doorobjlist[doornum].position) >> FIXED2TEXSHIFT) & TEXTUREMASK;

    if (lastside == 2 && lasttilehit == tilehit && lasttexture == texture)
    {
        s_postend[-1].width++;
        return;
    }

    lastside = 2;
    lasttilehit = tilehit;
    lasttexture = texture;

    p = s_postend++;
    p->x = (int16_t)pixx;
    p->width = 1;
    POST_RECORD_ICPT();                 /* height: OpenPosts (c9) */

    switch (doorobjlist[doornum].lock)
    {
        case dr_normal:
            doorpage = DOORWALL + 1;
            break;

        case dr_lock1:
        case dr_lock2:
        case dr_lock3:
        case dr_lock4:
            doorpage = DOORWALL + 7;
            break;

        case dr_elevator:
            doorpage = DOORWALL + 5;
            break;
    }

    p->flags = POST_RESOLVED;
    p->u.source = PM_GetPage(doorpage) + texture;
}

//==========================================================================

byte vgaCeiling[]=
{
#ifndef SPEAR
 0x1d,0x1d,0x1d,0x1d,0x1d,0x1d,0x1d,0x1d,0x1d,0xbf,
 0x4e,0x4e,0x4e,0x1d,0x8d,0x4e,0x1d,0x2d,0x1d,0x8d,
 0x1d,0x1d,0x1d,0x1d,0x1d,0x2d,0xdd,0x1d,0x1d,0x98,

 0x1d,0x9d,0x2d,0xdd,0xdd,0x9d,0x2d,0x4d,0x1d,0xdd,
 0x7d,0x1d,0x2d,0x2d,0xdd,0xd7,0x1d,0x1d,0x1d,0x2d,
 0x1d,0x1d,0x1d,0x1d,0xdd,0xdd,0x7d,0xdd,0xdd,0xdd
#else
 0x6f,0x4f,0x1d,0xde,0xdf,0x2e,0x7f,0x9e,0xae,0x7f,
 0x1d,0xde,0xdf,0xde,0xdf,0xde,0xe1,0xdc,0x2e,0x1d,0xdc
#endif
};

/*
=====================
=
= VGAClearScreen
=
=====================
*/

/* PC-FX: replaces the VGAClearScreen() full-screen pre-fill in the main
 * render path (see ThreeDRefresh) -- just picks this frame's ceiling color;
 * WallRefresh's per-column ScalePost() calls do the actual KRAM writes, only
 * for rows each wall post doesn't itself cover. Floor/ceiling themselves are
 * now the RAINBOW hardware layer (see platform/wolf_video.c); this just tells
 * it this level's ceiling color (a cheap two-palette-entry write, and a
 * no-op unless the color actually changed -- see WV_RainbowSetCeiling). */
void CeilFloorPrepareFrame (void)
{
    WV_RainbowSetCeiling(vgaCeiling[gamestate.episode*10+gamestate.mapon], s_floor_color);
    /* Advances GameLoop's WV_SceneFadeIn ramp, if one is active -- a cheap
     * no-op otherwise. This runs once per ACTUAL rendered gameplay frame
     * (ThreeDRefresh calls this every frame), which is what makes the fade
     * play out over real level graphics instead of over whatever static
     * screen was last drawn -- see WV_SceneFadeIn's comment. Drives RAINBOW
     * and the main KING palette in lockstep. */
    WV_SceneFrameTick();
}

/* PC-FX: fast clear of the 3D view to palette index 0 (transparent -- the
 * RAINBOW floor/ceiling layer shows through, see WV_RainbowSetCeiling() and
 * platform/wolf_video.c). One KRAM seek, then a tight manually-unrolled run
 * of write_kram(0) -- no per-pixel branch, no per-pixel address recompute,
 * nothing but the seek's own two instructions (king_kram_set_cursor,
 * always_inline) followed by a straight run of `out.h` -- stays in
 * registers/icache instead of looping FB_puti's index-pack shift/or per
 * word.
 *
 * 2026-07-21: clears the WHOLE page (KFB_PAGE_WORDS, 65536 words) now, not
 * just WV_VIEW_HEIGHT*KFB_ROW_WORDS -- under the transposed layout (see
 * pcfx_kram.h) the 208 valid rows per column are no longer a contiguous
 * prefix of the buffer (every one of the 256 columns has its own 48-word
 * unused tail at KRAM row x, offsets 208..255), so a prefix-only clear would
 * miss most columns' padding and clear the wrong columns entirely. This is
 * still a one-time (per fresh buffer) cost, not per-frame -- see below --
 * so clearing the extra ~12K words is a negligible, non-per-frame cost.
 * KFB_PAGE_WORDS/8 is exactly divisible by the unroll factor.
 *
 * NOT called per-frame: ScalePost's own seek (see above) already writes
 * every row of every column exactly once each frame -- a full-view clear on
 * top of that would make every wall-covered pixel cost two KRAM writes
 * again, exactly what 1173732 removed. Call this once, whenever a KRAM
 * buffer is about to start being driven by ScalePost's every-row-every-
 * column writes but might still hold something else (a previous static
 * screen, level-transition garbage, or -- with three rotating buffers, see
 * pcfx_kram.h -- simply never having been the gameplay target before): see
 * SetupGameLevel() in wl_game.c. */
void KingClear (void)
{
    unsigned n = KFB_PAGE_WORDS / 8u;

    WallCacheInvalidate();

    WV_AwaitBackBuffer();           /* the back buffer may still be on screen */
    FB_at(g_pcfx_fb_base, 1);
    while (n--)
    {
        write_kram(0); write_kram(0); write_kram(0); write_kram(0);
        write_kram(0); write_kram(0); write_kram(0); write_kram(0);
    }
}

/* PC-FX, PACKED layout (see pcfx_kram.h): iterate per COLUMN (the cheap,
 * contiguous KRAM direction) writing pair words. viewheight and the
 * ceiling/floor split at viewheight/2 are both even, so every pair word is
 * uniformly ceiling or uniformly floor -- no partner-byte merges needed
 * anywhere in this fill. */
void VGAClearScreen (void)
{
    byte ceiling=vgaCeiling[gamestate.episode*10+gamestate.mapon];

    int x, y;
#ifdef USE_SHADING
    for (x = 0; x < viewwidth; x++)
    {
        FB_at(g_pcfx_fb_base + FB_XOFFSET(x), 1);
        for (y = 0; y < viewheight / 2; y += 2)
        {
            byte c0 = shadetable[GetShade((viewheight / 2 - y) << 3)][ceiling];
            byte c1 = shadetable[GetShade((viewheight / 2 - (y + 1)) << 3)][ceiling];
            FB_put(FB_PACK(c0, c1));
        }
        for (; y < viewheight; y += 2)
        {
            byte c0 = shadetable[GetShade((y - viewheight / 2) << 3)][0x19];
            byte c1 = shadetable[GetShade(((y + 1) - viewheight / 2) << 3)][0x19];
            FB_put(FB_PACK(c0, c1));
        }
    }
#else
    {
        const uint16_t cw = FB_PACK(ceiling, ceiling);
        const uint16_t fw = FB_PACK(0x19, 0x19);
        for (x = 0; x < viewwidth; x++)
        {
            FB_at(g_pcfx_fb_base + FB_XOFFSET(x), 1);
            for (y = 0; y < viewheight / 2; y += 2)
                FB_put(cw);
            for (; y < viewheight; y += 2)
                FB_put(fw);
        }
    }
#endif
}

//==========================================================================

/*
=====================
=
= CalcRotate
=
=====================
*/

int CalcRotate (objtype *ob)
{
    int angle, viewangle;

    // this isn't exactly correct, as it should vary by a trig value,
    // but it is close enough with only eight rotations

#ifdef FIXCALCROTATE
    // PC-FX: no double soft-float on this toolchain; this was never trig,
    // just division by a `320.0` literal that promoted the whole expression
    // to double. Algebraically (centerx-ob->viewx) / (8*viewwidth/320.0) ==
    // (centerx-ob->viewx)*320 / (8*viewwidth) -- reorder to integer math.
    viewangle = player->angle + ((centerx - ob->viewx) * 320) / (8 * viewwidth);
#else
    viewangle = player->angle + (centerx - ob->viewx)/8;
#endif


    if (ob->obclass == rocketobj || ob->obclass == hrocketobj)
        angle = (viewangle-180) - ob->angle;
    else
        angle = (viewangle-180) - dirangle[ob->dir];

    angle+=ANGLES/16;
    while (angle>=ANGLES)
        angle-=ANGLES;
    while (angle<0)
        angle+=ANGLES;

    if (ob->state->rotate == 2)             // 2 rotation pain frame
        return 0;               // pain with shooting frame bugfix

    return angle/(ANGLES/8);
}


/*
=====================
=
= DrawScaleds
=
= Draws all objects that are visable
=
=====================
*/

void DrawScaleds (void)
{
    int       i,least,numvisable,height;
    byte      *visspot;
    statobj_t *statptr;
    objtype   *obj;
    visobj_t  *visptr,*visstep,*farthest;

    visptr = &vislist[0];

//
// place static objects
//
    for (statptr = &statobjlist[0] ; statptr !=laststatobj ; statptr++)
    {
        short tviewx, tviewheight;

        if ((visptr->shapenum = statptr->shapenum) == -1)
            continue;                                               // object has been deleted

        if (!spotvis[statptr->tilex][statptr->tiley])
            continue;                                               // not visable

        /* Write through locals, not &visptr->viewx/&visptr->viewheight directly:
         * those pointers alias vislist[], which the farthest-draw loop below
         * also reads/writes (visstep->viewheight, farthest->viewheight = 32000)
         * within the same function -- writing straight into the array through
         * an aliasing short* let a later read of the same slot pick up a stale
         * value instead of what TransformTile just computed (statics rendered
         * as invisible/degenerate while actors, which copy via a local object
         * field the same way TransformActor does, were unaffected). */
        if (TransformTile (statptr->tilex,statptr->tiley,
            &tviewx,&tviewheight) && statptr->flags & FL_BONUS)
        {
            GetBonus (statptr);
            if(statptr->shapenum == -1)
                continue;                                           // object has been taken
        }

        if (!tviewheight)
            continue;                                               // to close to the object

        if (visptr < &vislist[MAXVISABLE-1])    // don't let it overflow
        {
            visptr->viewx = tviewx;
            visptr->viewheight = tviewheight;
            visptr->tilex = statptr->tilex;
            visptr->tiley = statptr->tiley;
            visptr->flags = statptr->flags;
            visptr++;
        }
    }

//
// place active objects
//
    for (obj = player->next;obj;obj=obj->next)
    {
        if ((visptr->shapenum = obj->state->shapenum)==0)
            continue;                                               // no shape

        visspot = (byte *)&spotvis[obj->tilex][obj->tiley];

        //
        // could be in any of the nine surrounding tiles
        //
        if (*visspot
            || ( *(visspot-1) )
            || ( *(visspot+1) )
            || ( *(visspot-(MAPSIZE+1)) )
            || ( *(visspot-(MAPSIZE)) )
            || ( *(visspot-(MAPSIZE-1)) )
            || ( *(visspot+(MAPSIZE+1)) )
            || ( *(visspot+(MAPSIZE)) )
            || ( *(visspot+(MAPSIZE-1)) ) )
        {
            obj->active = ac_yes;
            TransformActor (obj);
            if (!obj->viewheight)
                continue;                                               // too close or far away

            visptr->viewx = obj->viewx;
            visptr->viewheight = obj->viewheight;
            if (visptr->shapenum == -1)
                visptr->shapenum = obj->temp1;  // special shape

            if (obj->state->rotate)
                visptr->shapenum += CalcRotate (obj);

            if (visptr < &vislist[MAXVISABLE-1])    // don't let it overflow
            {
                visptr->tilex = obj->tilex;
                visptr->tiley = obj->tiley;
                visptr->flags = obj->flags;
                visptr++;
            }
            obj->flags |= FL_VISABLE;
        }
        else
            obj->flags &= ~FL_VISABLE;
    }

//
// order from back to front (the same farthest-first selection the draw loop
// used to do in place; the order is kept so SpriteSigPass and DrawSprites
// walk the same sequence)
//
    numvisable = (int) (visptr-&vislist[0]);
    s_sprite_n = 0;

    if (!numvisable)
        return;                                                                 // no visable objects

    memset(s_sprite->taken, 0, (size_t)numvisable);
    for (i = 0; i<numvisable; i++)
    {
        least = 32000;
        for (visstep=&vislist[0] ; visstep<visptr ; visstep++)
        {
            if (s_sprite->taken[visstep - &vislist[0]])
                continue;
            height = visstep->viewheight;
            if (height < least)
            {
                least = height;
                farthest = visstep;
            }
        }

        //
        // If no visible object was found this pass, every remaining vislist
        // slot already holds the 32000 "drawn" sentinel, so there is nothing
        // left to draw.  Without this guard the loop re-draws the previous
        // `farthest` (whose viewheight is now 32000) at scale 4000 -- a single
        // sprite blown up to fill the whole screen.  This showed up as a
        // German guard "distorting fullscreen" once enough sprites were on
        // screen (a stale slot can be counted in numvisable but never receive
        // a fresh viewheight during vislist population).
        //
        if (least == 32000)
            break;

        s_sprite->order[s_sprite_n++] = (byte)(farthest - &vislist[0]);
        s_sprite->taken[farthest - &vislist[0]] = 1;
    }
}

/* Pass 1 of the sprite work: this frame's sprite composition per column, and
 * which columns can be kept. Runs after the cast (needs wallheight[] for the
 * occlusion test and the vislist) and BEFORE DrawPosts, which consults keep[]. */
static void SpriteSigPass (void)
{
    const uint32_t *prev = s_sprite->prev[WallCachePage()];
    int i;

    /* 2026-10 (c8): word clear (platform/wolf_memclear.S), not libc's byte
     * loop: 1 KB every frame, ~4,000 instructions down to ~300. */
    mem_zero_words_fast(s_sprite->cur, WV_SCREEN_WIDTH);
    for (i = 0; i < s_sprite_n; i++)
    {
        visobj_t *v = &vislist[s_sprite->order[i]];
        ScaleShapeColumns (v->viewx, v->shapenum, v->viewheight, s_sprite->cur);
    }
    for (i = 0; i < WV_SCREEN_WIDTH; i++)
    {
        uint32_t c = s_sprite->cur[i];
        s_sprite->keep[i] = (c != SPRSIG_NONE && c != SPRSIG_MULTI && c == prev[i]);
#ifdef WOLF_NO_SPRITEKEEP
        s_sprite->keep[i] = 0;          /* A/B testing only */
#endif
    }
}

/* Pass 2: draw, far to near, skipping kept columns (ScaleShape reads keep[]),
 * then remember the composition for this page. */
static void DrawSprites (void)
{
    uint32_t *prev = s_sprite->prev[WallCachePage()];
    int i;

    for (i = 0; i < s_sprite_n; i++)
    {
        visobj_t *v = &vislist[s_sprite->order[i]];
#ifdef USE_DIR3DSPR
        if (v->flags & FL_DIR_MASK)
            Transform3DShape (v);
        else
#endif
            ScaleShape (v->viewx, v->shapenum, v->viewheight, v->flags);
    }
    memcpy(prev, s_sprite->cur, sizeof(s_sprite->cur));
}

//==========================================================================

/*
==============
=
= DrawPlayerWeapon
=
= Draw the player's hands
=
==============
*/

int weaponscale[NUMWEAPONS] = {SPR_KNIFEREADY, SPR_PISTOLREADY,
    SPR_MACHINEGUNREADY, SPR_CHAINREADY};

/* The weapon is a HuC6270 VDC hardware sprite composited over the KING scene --
 * NOT scaled into KRAM (the old SimpleScaleShape path blew the art up to ~208
 * fat-pixels and overflowed the view). The generator (gen_wolf_weapons.py)
 * prescales the native 64x64 art 2x to 128x128 (8x2 VDC sprite cells) so it is a
 * sensible on-screen size. Center the 128px-wide sprite under the crosshair
 * (viewwidth/2 = 128 -> x_left 64) and anchor its bottom at the screen bottom. */
#define WEP_VDC_W        128                                        /* 2x prescaled */
#define WEP_VDC_X_LEFT   ((WV_SCREEN_WIDTH - WEP_VDC_W) / 2)         /* 64 */
#define WEP_VDC_Y_TOP    ((int)WV_SCREEN_HEIGHT - WEP_VDC_W)         /* 112 -> bottom edge */

void DrawPlayerWeapon (void)
{
    int fidx;

    pcfx_weapon_begin();

#ifndef SPEAR
    if (gamestate.victoryflag)
    {
        pcfx_weapon_end();      /* no weapon during the victory/deathcam sequence */
        return;
    }
#endif

    if (gamestate.weapon != -1)
    {
        fidx = pcfx_weapon_lookup(gamestate.weapon, gamestate.weaponframe);
        if (fidx >= 0)
            pcfx_weapon_add(0, fidx, WEP_VDC_X_LEFT, WEP_VDC_Y_TOP);
    }

    pcfx_weapon_end();
}


//==========================================================================


/*
=====================
=
= CalcTics
=
=====================
*/

/* PC-FX: presentation is vsync-locked (one WV_PresentFrame() per field), so
 * there's no real wall-clock to derive variable tic counts from the way
 * SDL_GetTicks() did. PCFX_TicsCounter (see wl_def.h GetTicks()) is bumped
 * by a fixed amount once per present; CalcTics() just reads the delta since
 * the last refresh off of that, same shape as the original (lasttimecount
 * bookkeeping, MAXTICS clamp) minus the real-time wait/Delay step, which
 * doesn't apply to a vsync-paced loop.
 */
void CalcTics (void)
{
#ifdef WOLF_TEST_FIXEDTICS
    /* TEST BUILDS ONLY (EXTRA=-DWOLF_TEST_FIXEDTICS): a fixed 2 tics per
     * rendered frame, so two builds fed the same input at the same frame
     * numbers reach identical game states regardless of render speed and
     * their frame buffers can be compared hash for hash. Never ship. */
    tics = 2;
    lasttimecount = GetTicks();
    return;
#endif
//
// calculate tics since last refresh for adaptive timing
//
    if (lasttimecount > (int32_t) GetTimeCount())
        lasttimecount = GetTimeCount();    // if the game was paused a LONG time

    tics = GetTicks() - lasttimecount;
    if(!tics)
        tics = 1;

    lasttimecount += tics;

    if (tics>MAXTICS)
        tics = MAXTICS;
}


//==========================================================================


/* ---------------------------------------------------------------------------
 * PC-FX: PUSHWALL PATHS, OUTLINED OUT OF WallRefresh's HOT LOOP.
 *
 * WallRefresh compiled to 5656 bytes -- five and a half times the V810's
 * ENTIRE 1 KB direct-mapped instruction cache -- and a headless V810 profile
 * of the movement benchmark charged it 32.5M icache misses, 46% of every miss
 * in the program and 0.63 misses per instruction executed (CPI 4.07): the
 * per-column loop was being streamed out of DRAM in its entirety, every
 * column, and it evicted ScalePost_Column/Hit*Wall on the way through.
 *
 * Nearly all of that bulk is sliding-pushwall handling: three big blocks that
 * only run when a pushwall is actually in motion in the traced tile
 * (`tilehit == BIT_WALL`, or the player standing in a pushwall's back tile) --
 * i.e. a handful of columns on a handful of frames per level. Moving them into
 * noinline leaf functions leaves the genuinely hot code (angle setup, the two
 * DDA loops, the tilehit dispatch) as the only thing competing for the icache.
 *
 * The bodies below are moved VERBATIM from the loops they came out of; only
 * the control flow at the edges is re-expressed, since `goto passvert` /
 * `goto passhoriz` / falling through to `break` can't cross a function
 * boundary:
 *      return 0  ==  the old `goto passvert` / `goto passhoriz`
 *                    (not a hit here, keep tracing)
 *      return 1  ==  the old fall-through to `break`
 *                    (a wall was drawn, this column is done)
 * xstep/ystep are WallRefresh locals, so they come in as arguments; everything
 * else these touch (xtile/ytile/x-y-intercept/tilehit/texdelta/pwall*) is a
 * file-scope global they already used directly.
 * ------------------------------------------------------------------------ */

/* c11: not static -- platform/wolf_wallrefresh.S calls these. */
int PushWallBackTile (int32_t xstep, int32_t ystep);
int TraceVertDoor (int32_t ystep);
int TraceHorizDoor (int32_t xstep);
int PushWallVert (int32_t xstep, int32_t ystep);
int PushWallHoriz (int32_t xstep, int32_t ystep);

/* Player is standing in the back tile of a moving pushwall -- the pre-loop
 * special case. Returns nonzero if it drew this column (old `continue`). */
__attribute__((noinline)) int PushWallBackTile (int32_t xstep, int32_t ystep)
{
    fixed xinttemp, yinttemp;

    if ((pwalldir == di_east && xtilestep == 1) || (pwalldir == di_west && xtilestep == -1))
    {
        yinttemp = yintercept - ((ystep * (64 - pwallpos)) >> 6);

        //
        //  trace hit vertical pushwall back?
        //
        if (yinttemp >> TILESHIFT == focalty)
        {
            if (pwalldir == di_east)
                xintercept = (focaltx << TILESHIFT) + (pwallpos << 10);
            else
                xintercept = ((focaltx << TILESHIFT) - TILEGLOBAL) + ((64 - pwallpos) << 10);

            yintercept = yinttemp;
            yinttile = yintercept >> TILESHIFT;
            tilehit = pwalltile;
            HitVertWall(xintercept, yintercept, xtile, tilehit);
            return 1;
        }
    }
    else if ((pwalldir == di_south && ytilestep == 1) || (pwalldir == di_north && ytilestep == -1))
    {
        xinttemp = xintercept - ((xstep * (64 - pwallpos)) >> 6);

        //
        // trace hit horizontal pushwall back?
        //
        if (xinttemp >> TILESHIFT == focaltx)
        {
            if (pwalldir == di_south)
                yintercept = (focalty << TILESHIFT) + (pwallpos << 10);
            else
                yintercept = ((focalty << TILESHIFT) - TILEGLOBAL) + ((64 - pwallpos) << 10);

            xintercept = xinttemp;
            xinttile = xintercept >> TILESHIFT;
            tilehit = pwalltile;
            HitHorizWall(xintercept, yintercept, ytile, tilehit);
            return 1;
        }
    }
    return 0;
}


/* Vertical trace hit a door tile. Doors, like pushwalls, are rare enough per
 * frame that their handling has no business sitting in WallRefresh's hot loop
 * competing for a 1 KB icache -- see the PushWall* outlining above for the
 * measurement that motivated it. Body moved verbatim; 0 == the old
 * `goto passvert`, 1 == the old fall-through to `break`. */
__attribute__((noinline)) int TraceVertDoor (int32_t ystep)
{
    doorobj_t *door;
    fixed      yinttemp;

    door = &doorobjlist[tilehit & ~BIT_DOOR];

    if (door->action == dr_open)
        return 0;                            // door is open, continue tracing

    yinttemp = yintercept + (ystep >> 1);    // add halfstep to current intercept position

    //
    // midpoint is outside tile, so it hit the side of the wall before a door
    //
    if (yinttemp >> TILESHIFT != yinttile)
        return 0;

    if (door->action != dr_closed)
    {
        //
        // the trace hit the door plane at pixel position yintercept, see if the door is
        // closed that much
        //
        if ((word)yinttemp < door->position)
            return 0;
    }

    yintercept = yinttemp;
    xintercept = ((fixed)xtile << TILESHIFT) + (TILEGLOBAL/2);

    HitVertDoor();
    return 1;
}

/* Horizontal trace hit a door tile -- see TraceVertDoor. */
__attribute__((noinline)) int TraceHorizDoor (int32_t xstep)
{
    doorobj_t *door;
    fixed      xinttemp;

    door = &doorobjlist[tilehit & ~BIT_DOOR];

    if (door->action == dr_open)
        return 0;                            // door is open, continue tracing

    xinttemp = xintercept + (xstep >> 1);    // add half step to current intercept position

    //
    // midpoint is outside tile, so it hit the side of the wall before a door
    //
    if (xinttemp >> TILESHIFT != xinttile)
        return 0;

    if (door->action != dr_closed)
    {
        //
        // the trace hit the door plane at pixel position xintercept, see if the door is
        // closed that much
        //
        if ((word)xinttemp < door->position)
            return 0;
    }

    xintercept = xinttemp;
    yintercept = ((fixed)ytile << TILESHIFT) + (TILEGLOBAL/2);

    HitHorizDoor();
    return 1;
}

/* Vertical trace hit a sliding wall (tilehit == BIT_WALL). 0 = `passvert`. */
__attribute__((noinline)) int PushWallVert (int32_t xstep, int32_t ystep)
{
    fixed yinttemp;
    int   pwallposnorm, pwallposinv, pwallposi;

    if (pwalldir == di_west || pwalldir == di_east)
    {
        if (pwalldir == di_west)
        {
            pwallposnorm = 64 - pwallpos;
            pwallposinv = pwallpos;
        }
        else
        {
            pwallposnorm = pwallpos;
            pwallposinv = 64 - pwallpos;
        }

        if ((pwalldir == di_east && xtile == pwallx && yinttile == pwally)
         || (pwalldir == di_west && !(xtile == pwallx && yinttile == pwally)))
        {
            yinttemp = yintercept + ((ystep * pwallposnorm) >> 6);

            if (yinttemp >> TILESHIFT != yinttile)
                return 0;

            yintercept = yinttemp;
            xintercept = (((fixed)xtile << TILESHIFT) + TILEGLOBAL) - (pwallposinv << 10);
            yinttile = yintercept >> TILESHIFT;
            tilehit = pwalltile;

            HitVertWall(xintercept, yintercept, xtile, tilehit);
        }
        else
        {
            yinttemp = yintercept + ((ystep * pwallposinv) >> 6);

            if (yinttemp >> TILESHIFT != yinttile)
                return 0;

            yintercept = yinttemp;
            xintercept = ((fixed)xtile << TILESHIFT) - (pwallposinv << 10);
            yinttile = yintercept >> TILESHIFT;
            tilehit = pwalltile;

            HitVertWall(xintercept, yintercept, xtile, tilehit);
        }
    }
    else
    {
        if (pwalldir == di_north)
            pwallposi = 64 - pwallpos;
        else
            pwallposi = pwallpos;

        if ((pwalldir == di_south && (word)yintercept < (pwallposi << 10))
         || (pwalldir == di_north && (word)yintercept > (pwallposi << 10)))
        {
            if (xtile == pwallx && yinttile == pwally)
            {
                if ((pwalldir == di_south && (int32_t)((word)yintercept) + ystep < (pwallposi << 10))
                 || (pwalldir == di_north && (int32_t)((word)yintercept) + ystep > (pwallposi << 10)))
                    return 0;

                //
                // set up a horizontal intercept position
                //
                if (pwalldir == di_south)
                    yintercept = (yinttile << TILESHIFT) + (pwallposi << 10);
                else
                    yintercept = ((yinttile << TILESHIFT) - TILEGLOBAL) + (pwallposi << 10);

                xintercept -= (xstep * (64 - pwallpos)) >> 6;
                xinttile = xintercept >> TILESHIFT;
                tilehit = pwalltile;

                HitHorizWall(xintercept, yintercept, ytile, tilehit);
            }
            else
            {
                texdelta = pwallposi << 10;
                xintercept = (fixed)xtile << TILESHIFT;
                tilehit = pwalltile;

                HitVertWall(xintercept, yintercept, xtile, tilehit);
            }
        }
        else
        {
            if (xtile == pwallx && yinttile == pwally)
            {
                texdelta = pwallposi << 10;
                xintercept = (fixed)xtile << TILESHIFT;
                tilehit = pwalltile;

                HitVertWall(xintercept, yintercept, xtile, tilehit);
            }
            else
            {
                if ((pwalldir == di_south && (int32_t)((word)yintercept) + ystep > (pwallposi << 10))
                 || (pwalldir == di_north && (int32_t)((word)yintercept) + ystep < (pwallposi << 10)))
                    return 0;

                //
                // set up a horizontal intercept position
                //
                if (pwalldir == di_south)
                    yintercept = (yinttile << TILESHIFT) - ((64 - pwallpos) << 10);
                else
                    yintercept = (yinttile << TILESHIFT) + ((64 - pwallpos) << 10);

                xintercept -= (xstep * pwallpos) >> 6;
                xinttile = xintercept >> TILESHIFT;
                tilehit = pwalltile;

                HitHorizWall(xintercept, yintercept, ytile, tilehit);
            }
        }
    }
    return 1;
}

/* Horizontal trace hit a sliding wall (tilehit == BIT_WALL). 0 = `passhoriz`. */
__attribute__((noinline)) int PushWallHoriz (int32_t xstep, int32_t ystep)
{
    fixed xinttemp;
    int   pwallposnorm, pwallposinv, pwallposi;

    if (pwalldir == di_north || pwalldir == di_south)
    {
        if (pwalldir == di_north)
        {
            pwallposnorm = 64 - pwallpos;
            pwallposinv = pwallpos;
        }
        else
        {
            pwallposnorm = pwallpos;
            pwallposinv = 64 - pwallpos;
        }

        if ((pwalldir == di_south && xinttile == pwallx && ytile == pwally)
         || (pwalldir == di_north && !(xinttile == pwallx && ytile == pwally)))
        {
            xinttemp = xintercept + ((xstep * pwallposnorm) >> 6);

            if (xinttemp >> TILESHIFT != xinttile)
                return 0;

            xintercept = xinttemp;
            yintercept = (((fixed)ytile << TILESHIFT) + TILEGLOBAL) - (pwallposinv << 10);
            xinttile = xintercept >> TILESHIFT;
            tilehit = pwalltile;

            HitHorizWall(xintercept, yintercept, ytile, tilehit);
        }
        else
        {
            xinttemp = xintercept + ((xstep * pwallposinv) >> 6);

            if (xinttemp >> TILESHIFT != xinttile)
                return 0;

            xintercept = xinttemp;
            yintercept = ((fixed)ytile << TILESHIFT) - (pwallposinv << 10);
            xinttile = xintercept >> TILESHIFT;
            tilehit = pwalltile;

            HitHorizWall(xintercept, yintercept, ytile, tilehit);
        }
    }
    else
    {
        if (pwalldir == di_west)
            pwallposi = 64 - pwallpos;
        else
            pwallposi = pwallpos;

        if ((pwalldir == di_east && (word)xintercept < (pwallposi << 10))
         || (pwalldir == di_west && (word)xintercept > (pwallposi << 10)))
        {
            if (xinttile == pwallx && ytile == pwally)
            {
                if ((pwalldir == di_east && (int32_t)((word)xintercept) + xstep < (pwallposi << 10))
                 || (pwalldir == di_west && (int32_t)((word)xintercept) + xstep > (pwallposi << 10)))
                    return 0;

                //
                // set up a vertical intercept position
                //
                yintercept -= (ystep * (64 - pwallpos)) >> 6;
                yinttile = yintercept >> TILESHIFT;

                if (pwalldir == di_east)
                    xintercept = (xinttile << TILESHIFT) + (pwallposi << 10);
                else
                    xintercept = ((xinttile << TILESHIFT) - TILEGLOBAL) + (pwallposi << 10);

                tilehit = pwalltile;

                HitVertWall(xintercept, yintercept, xtile, tilehit);
            }
            else
            {
                texdelta = pwallposi << 10;
                yintercept = ytile << TILESHIFT;
                tilehit = pwalltile;

                HitHorizWall(xintercept, yintercept, ytile, tilehit);
            }
        }
        else
        {
            if (xinttile == pwallx && ytile == pwally)
            {
                texdelta = pwallposi << 10;
                yintercept = ytile << TILESHIFT;
                tilehit = pwalltile;

                HitHorizWall(xintercept, yintercept, ytile, tilehit);
            }
            else
            {
                if ((pwalldir == di_east && (int32_t)((word)xintercept) + xstep > (pwallposi << 10))
                 || (pwalldir == di_west && (int32_t)((word)xintercept) + xstep < (pwallposi << 10)))
                    return 0;

                //
                // set up a vertical intercept position
                //
                yintercept -= (ystep * pwallpos) >> 6;
                yinttile = yintercept >> TILESHIFT;

                if (pwalldir == di_east)
                    xintercept = (xinttile << TILESHIFT) - ((64 - pwallpos) << 10);
                else
                    xintercept = (xinttile << TILESHIFT) + ((64 - pwallpos) << 10);

                tilehit = pwalltile;

                HitVertWall(xintercept, yintercept, xtile, tilehit);
            }
        }
    }
    return 1;
}

/*
=====================
=
= WallRefresh
=
= For each column of pixels on screen, cast a ray from the player
= to the nearest wall
=
= There is no check to stop the ray from passing outside of the map
= boundaries, so it is the map designer's responsibility to make sure there
= are solid walls covering the entire outer edge of each map
=
=====================
*/

/* Second pass of the cast phase: finish the posts the trace loop only recorded
 * (see openrec_t). Runs once per frame over ~40 records, so the ~750 bytes of
 * code it holds -- CalcHeight, the wallpic tables, PM_GetWallPage -- is
 * resident only here instead of inside the 256-column trace loop.
 *
 * c9: it also works out every post's height (DEFERRED POST HEIGHTS);
 * platform/pcfx_hot.ld places it and CalcHeight so this pass does not evict
 * itself. */
/* 2026-10 (c11): the loop below, with CalcHeightXY inlined, is now
 * platform/wolf_openposts.S (see the comment there). The C version stays as
 * the reference, built with -DWOLF_OPENPOSTS_C. */
extern void OpenPosts_Loop(postrec_t *p, postrec_t *end, const posticpt_t *icpt);

#ifndef WOLF_OPENPOSTS_C
static inline void OpenPosts (void)
{
    OpenPosts_Loop(s_postlist, s_postend, s_icpt);
}
#else
static __attribute__((noinline)) void WOLF_HOTFN(OpenPosts) OpenPosts (void)
{
    postrec_t *p;
    int16_t *const wallh = wallheight;

    for (p = s_postlist; p != s_postend; p++)
    {
        const unsigned f = p->flags;

        /* The post's height, from the intercepts its trace recorded -- see
         * DEFERRED POST HEIGHTS. */
        {
            const posticpt_t *const ic = s_icpt + p->x;
            p->height = CalcHeightXY(ic->x, ic->y);
        }

        if (!(f & POST_RESOLVED))
        {
            /* Read the record out before writing the pointer that shares its
             * word (see postrec_t's union). */
            const unsigned hit = p->u.open.hit;
            const int      tex = p->u.open.tex;
            const word *const tab = (f & POST_HORIZ) ? horizwall : vertwall;
            int wallpic;

            if (hit & BIT_WALL)
                wallpic = (f & POST_ADJDOOR)
                          ? (DOORWALL + ((f & POST_HORIZ) ? 2 : 3))
                          : tab[hit & ~BIT_WALL];
            else
                wallpic = tab[hit];

            p->u.source = PM_GetWallPage(wallpic) + tex;
        }

        /* wallheight[] per column, from the finished post span -- every column
         * of the view belongs to exactly one post, so this covers all of them. */
        {
            int16_t       *w   = wallh + p->x;
            int16_t *const end = w + p->width;
            const int16_t  h   = p->height;

            do { *w++ = h; } while (w != end);
        }
    }
}
#endif

/* ---- THE TRACE LOOP'S STATE LIVES IN REGISTERS -----------------------------
 *
 * The nine values the DDA steps -- the two intercepts, the two tile
 * coordinates, the two intercept-tile coordinates, the two tile steps and the
 * hit tile -- are file-scope (g_cast) because the hit/door/pushwall handlers
 * read them. That is fine at the boundary, but it also meant gcc had to treat
 * every one of them as memory INSIDE the loop: a movement profile showed the
 * compiled inner step reloading yintercept/xtilestep and storing back
 * yintercept/xtile/yinttile on EVERY iteration, plus rebuilding the tilemap and
 * spotvis base addresses each time (no small-data area on this toolchain -- see
 * g_cast's comment). About half the work of a DDA step was that bookkeeping,
 * and the bytes it takes are charged to the function that misses the V810's
 * 1 KB direct-mapped icache more than any other in the program.
 *
 * So the loop steps LOCALS, and publishes them to g_cast only where control
 * genuinely leaves it: before a handler call, once per column at most. Handlers
 * that can change the state (doors and pushwalls that decline the hit and let
 * the trace continue) are read back through CAST_RELOAD, so their view of the
 * world stays exactly what it was when they ran inline. */
#define CAST_SYNC()                                                            \
    do {                                                                       \
        xintercept = xi;   yintercept = yi;                                    \
        xinttile   = xit;  yinttile   = yit;                                   \
        xtile      = (short)xt;  ytile = (short)yt;                            \
        tilehit    = (word)th;                                                 \
    } while (0)

#define CAST_RELOAD()                                                          \
    do {                                                                       \
        xi  = xintercept;  yi  = yintercept;                                   \
        xit = xinttile;    yit = yinttile;                                     \
        xt  = xtile;       yt  = ytile;                                        \
    } while (0)

/* 2026-10 (c11): the column loop below is now platform/wolf_wallrefresh.S
 * (see the comment there); this function keeps the per-frame parts around
 * it. The C loop stays as the reference, built with -DWOLF_WALLREFRESH_C. */
extern void WallRefresh_Cast(int backtile);

#ifndef WOLF_WALLREFRESH_C
void WOLF_HOTFN(WallRefresh) WallRefresh (void)
{
    lastside = -1;                      /* no post pending -- see coalescing
                                           comment near postrec_t            */
    if (s_cast_reuse)
        return;                         /* previous frame's list, wallheight and
                                           spotvis stand (see CastUnchanged) */
    s_postend = s_postlist;             /* start this frame's post list      */
    WallRefresh_Cast(tilemap[focaltx][focalty] == BIT_WALL);
    OpenPosts ();
}
#else
void WOLF_HOTFN(WallRefresh) WallRefresh (void)
{
    int16_t   angle;
    int32_t   xstep,ystep;
    longword  xpartial,ypartial;

    /* Loop-invariant, but file-scope, so gcc must assume the outlined hit,
     * post-open and pushwall handlers below could write them, and reloads all
     * three every column. They cannot -- nothing in the cast chain touches the
     * view geometry or the tangent table -- so read them once. */
    const int      vieww = viewwidth;
    const int32_t *ftan  = finetangent;
    const int16_t  mid   = midangle;

    /* Whether the player stands in the back tile of a moving pushwall depends
     * only on the frame's focal tile, so it is one test per frame, not one per
     * column (it used to be re-read and re-compared 256 times). */
    const int backtile = (tilemap[focaltx][focalty] == BIT_WALL);

    /* tilemap[t] and spotvis[t] are the SAME tile index, one step apart in the
     * loop, but two file-scope arrays: the V810 has to rebuild a 32-bit base
     * address for each (no small-data area -- see g_cast) and redo the
     * <<MAPSHIFT every time. One base plus the constant distance between the
     * two arrays turns the second access into a displacement off the pointer
     * the first one already formed. */
    byte *const     tmap  = &tilemap[0][0];
    const ptrdiff_t spotd = (byte *)&spotvis[0][0] - tmap;

    lastside = -1;                      /* no post pending -- see coalescing
                                           comment near postrec_t            */
    if (s_cast_reuse)
        return;                         /* previous frame's list, wallheight and
                                           spotvis stand (see CastUnchanged) */
    s_postend = s_postlist;             /* start this frame's post list      */
    for (pixx = 0; pixx < vieww; pixx++)
    {
        int32_t  xi, yi;                /* xintercept, yintercept            */
        int      xt, yt;                /* xtile, ytile                      */
        int      xit, yit;              /* xinttile, yinttile                */
        int      xts, yts;              /* xtilestep, ytilestep              */
        unsigned th;                    /* tilehit                           */
        byte    *tp;                    /* &tilemap[tile]; +spotd is spotvis  */

        /* No KING KRAM cursor run or VDC VRAM stream is open here -- every
         * drawer below re-seeks its own cursor -- so this is a valid
         * pcfx_present.h poll site; catches the vblank window mid-render
         * instead of paying it as a blind spin in the next frame's
         * pcfx_present_flush(). */
        pcfx_present_tick_column((unsigned)pixx);

        //
        // setup to trace a ray through pixx view pixel
        //
        angle = mid + pixelangle[pixx];                     // delta for this pixel

        if (angle < 0)                                      // -90 - -1 degree arc
            angle += ANG360;                                // -90 is the same as 270
        if (angle >= ANG360)                                // 360-449 degree arc
            angle -= ANG360;                                // -449 is the same as 89

        //
        // setup xstep/ystep based on angle
        //
        if (angle < ANG180)
        {
            if (angle < ANG90)
            {
                xts = 1;  yts = -1;
                xstep = ftan[ANG90 - 1 - angle];
                ystep = -ftan[angle];
                xpartial = xpartialup;  ypartial = ypartialdown;
            }
            else
            {
                xts = -1;  yts = -1;
                xstep = -ftan[angle - ANG90];
                ystep = -ftan[ANG180 - 1 - angle];
                xpartial = xpartialdown;  ypartial = ypartialdown;
            }
        }
        else if (angle < ANG270)
        {
            xts = -1;  yts = 1;
            xstep = -ftan[ANG270 - 1 - angle];
            ystep = ftan[angle - ANG180];
            xpartial = xpartialdown;  ypartial = ypartialup;
        }
        else
        {
            xts = 1;  yts = 1;
            xstep = ftan[angle - ANG270];
            ystep = ftan[ANG360 - 1 - angle];
            xpartial = xpartialup;  ypartial = ypartialup;
        }

        /* The handlers read the two steps out of g_cast; they never change
         * within a column, so they go out once here and are stepped from
         * registers below. */
        xtilestep = (short)xts;
        ytilestep = (short)yts;

        //
        // initialise variables for intersection testing
        //
        yi  = WallFixedMul(ystep,xpartial) + viewy;
        yit = yi >> TILESHIFT;
        xt  = focaltx + xts;

        xi  = WallFixedMul(xstep,ypartial) + viewx;
        xit = xi >> TILESHIFT;
        yt  = focalty + yts;

        th  = 0;
        texdelta = 0;

        //
        // special treatment when player is in back tile of pushwall
        //
        if (__builtin_expect(backtile, 0))
        {
            CAST_SYNC();
            if (PushWallBackTile (xstep, ystep))
                continue;
            CAST_RELOAD();
        }

//
// trace along this angle until we hit a wall
//
// CORE LOOP!
//
        while (1)
        {
            //
            // check intersections with vertical walls
            //
            if ((xt - xts) == xit && (yt - yts) == yit)
                yit = yt;

            if ((yts == -1 && yit <= yt) || (yts == 1 && yit >= yt))
                goto horizentry;
vertentry:
#ifdef REVEALMAP
            mapseen[xt][yit] = true;
#endif
            tp = tmap + ((unsigned)xt << MAPSHIFT) + (unsigned)yit;
            th = *tp;

            if (th)
            {
                if (__builtin_expect(th & BIT_DOOR, 0))
                {
                    //
                    // hit a vertical door (outlined -- see TraceVertDoor)
                    //
                    CAST_SYNC();
                    if (!TraceVertDoor (ystep))
                    {
                        CAST_RELOAD();
                        goto passvert;
                    }
                }
                else if (__builtin_expect(th == BIT_WALL, 0))
                {
                    //
                    // hit a sliding vertical wall (outlined -- see PushWallVert)
                    //
                    CAST_SYNC();
                    if (!PushWallVert (xstep, ystep))
                    {
                        CAST_RELOAD();
                        goto passvert;
                    }
                }
                else
                {
                    xi = (fixed)xt << TILESHIFT;

                    HitVertWall(xi, yi, xt, th);
                }

                break;
            }

passvert:
            //
            // mark the tile as visible and setup for next step
            //
            tp[spotd] = true;
            xt  += xts;
            yi  += ystep;
            yit  = yi >> TILESHIFT;
        }

        continue;

        while (1)
        {
            //
            // check intersections with horizontal walls
            //
            if ((xt - xts) == xit && (yt - yts) == yit)
                xit = xt;

            if ((xts == -1 && xit <= xt) || (xts == 1 && xit >= xt))
                goto vertentry;

horizentry:
#ifdef REVEALMAP
            mapseen[xit][yt] = true;
#endif
            tp = tmap + ((unsigned)xit << MAPSHIFT) + (unsigned)yt;
            th = *tp;

            if (th)
            {
                if (__builtin_expect(th & BIT_DOOR, 0))
                {
                    //
                    // hit a horizontal door (outlined -- see TraceHorizDoor)
                    //
                    CAST_SYNC();
                    if (!TraceHorizDoor (xstep))
                    {
                        CAST_RELOAD();
                        goto passhoriz;
                    }
                }
                else if (__builtin_expect(th == BIT_WALL, 0))
                {
                    //
                    // hit a sliding horizontal wall (outlined -- see PushWallHoriz)
                    //
                    CAST_SYNC();
                    if (!PushWallHoriz (xstep, ystep))
                    {
                        CAST_RELOAD();
                        goto passhoriz;
                    }
                }
                else
                {
                    yi = (fixed)yt << TILESHIFT;

                    HitHorizWall(xi, yi, yt, th);
                }

                break;
            }

passhoriz:
            //
            // mark the tile as visible and setup for next step
            //
            tp[spotd] = true;
            yt  += yts;
            xi  += xstep;
            xit  = xi >> TILESHIFT;
        }
    }

    /* The trace loop is finished, so its code is out of the way: resolve every
     * post the frame opened (heights, texture pages, wallheight spans) with
     * only this pass's own ~600 bytes competing for the icache. */
    OpenPosts ();
    /* DrawPosts now runs from ThreeDRefresh, after the sprite signature pass
     * (it needs to know which sprite columns can be kept). Still one batch,
     * still before any sprite is drawn. */
}
#endif



/*
====================
=
= Setup3DView
=
====================
*/

void Setup3DView (void)
{
    viewangle = player->angle;
    midangle = viewangle * (FINEANGLES / ANGLES);

    viewsin = sintable[viewangle];
    viewcos = costable[viewangle];

    viewx = player->x - FixedMul(focallength,viewcos);
    viewy = player->y + FixedMul(focallength,viewsin);

    focaltx = (short)(viewx>>TILESHIFT);
    focalty = (short)(viewy>>TILESHIFT);

    xpartialdown = viewx&(TILEGLOBAL-1);
    xpartialup = xpartialdown ^ (TILEGLOBAL - 1);
    ypartialdown = viewy&(TILEGLOBAL-1);
    ypartialup = ypartialdown ^ (TILEGLOBAL - 1);
}

//==========================================================================

/*
========================
=
= ThreeDRefresh
=
========================
*/

/* (mem_zero_words_fast, platform/wolf_memclear.S, is declared with the
 * sprite tables above; spotvis is cleared with it below.) */
void ThreeDRefresh (void)
{
    WV_BeginFrame ();

    Setup3DView ();

    SpriteCacheInit ();
    s_cast_reuse = CastUnchanged ();
#ifdef WOLF_NO_CASTREUSE
    s_cast_reuse = 0;                   /* A/B testing only */
#endif
#ifdef WOLF_PCFX_DIAG
    /* MEASUREMENT BUILDS ONLY (EXTRA=-DWOLF_PCFX_DIAG): the FX-PAD MODE 2
     * switch turns the renderer into a cost probe for the on-screen counter.
     *   MODE 2 on            : cast runs, wall posts are NOT drawn (no KRAM
     *                          wall writes, no Build/Blast). Picture is wrong.
     *   MODE 2 on + SELECT   : cast skipped as well (geometry frozen).
     * normal - (MODE 2)            = wall drawing cost (writes + scaler)
     * (MODE 2) - (MODE 2 + SELECT) = cast cost
     * (MODE 2 + SELECT)            = everything else (logic, sprites, HUD, present) */
    {
        unsigned pad = WV_PollPad ();
        s_diag_nowalls = (pad & WV_PAD_MODE2) != 0;
        if (s_diag_nowalls && (pad & WV_PAD_RUN) && s_castkey.valid)
            s_cast_reuse = 1;
    }
#endif
    if (!s_cast_reuse)
    {
//
// clear out the traced array (kept from the previous frame when the cast is
// reused: identical geometry gives identical visibility)
//
    mem_zero_words_fast(spotvis, MAPAREA / sizeof(int32_t));
#ifdef PLAYDEMOLIKEORIGINAL      // ADDEDFIX 30 - Chris
    if (DEMOCOND_SDL)
#endif
    if (!tilemap[player->tilex][player->tiley] ||
         tilemap[player->tilex][player->tiley] & BIT_DOOR)
    spotvis[player->tilex][player->tiley] = true;       // Detect all sprites over player fix
    }
#ifdef REVEALMAP
    mapseen[player->tilex][player->tiley] = true;
#endif

//
// follow the walls from there to the right, drawing as we go
//
#ifdef USE_SHADING
    VGAClearScreen ();
#else
    CeilFloorPrepareFrame ();
#endif
#if defined(USE_FEATUREFLAGS) && defined(USE_STARSKY)
    if(GetFeatureFlags() & FF_STARSKY)
        DrawStarSky();
#endif

    WallRefresh ();

#ifdef USE_PARALLAX
#ifdef USE_FEATUREFLAGS
    if (GetFeatureFlags() & FF_PARALLAXSKY)
#endif
        DrawParallax();
#endif

#if defined(USE_FEATUREFLAGS) && defined(USE_CLOUDSKY)
    if(GetFeatureFlags() & FF_CLOUDSKY)
        DrawCloudPlanes ();
#endif

#ifdef USE_FLOORCEILINGTEX
    DrawPlanes ();
#endif

//
// sprites: visibility + order, then the per-column signatures, then the wall
// posts (which may now keep unchanged sprite columns), then the sprites
//
    DrawScaleds();                  // place + order (no drawing)
    SpriteSigPass();
    lastside = -1;

//
// everything above was CPU-only. The back buffer is the one the previous
// frame took off screen, and it is still being displayed until that frame's
// flip has run in vblank (two buffers in opposite KRAM banks -- see
// platform/pcfx_kram.h). Wait for it here, right before the first KRAM write,
// so the cast and the sprite bookkeeping have already covered most of the wait.
//
    WV_AwaitBackBuffer();
#ifdef WOLF_PCFX_DIAG
    if (!s_diag_nowalls)
#endif
    DrawPosts();
    DrawSprites();

#if defined(USE_FEATUREFLAGS) && defined(USE_RAIN)
    if(GetFeatureFlags() & FF_RAIN)
        DrawRain();
#endif
#if defined(USE_FEATUREFLAGS) && defined(USE_SNOW)
    if(GetFeatureFlags() & FF_SNOW)
        DrawSnow();
#endif

    DrawPlayerWeapon ();    // draw player's hands (VDC hardware sprite)

    DrawHUD ();             // bottom-left face + ammo overlay (into KRAM)

    if(Keyboard[sc_Tab] && viewsize == 21 && gamestate.weapon != -1)
        ShowActStatus();

//
// show screen and time last cycle
//

    if (fizzlein)
    {
        FizzleFade(screenBuffer, 0, 0, screenWidth, screenHeight, 20, false);
        fizzlein = false;

        lasttimecount = GetTimeCount();          // don't make a big tic count
    }
    else
    {
#ifndef REMDEBUG
        if (fpscounter)
        {
            fontnumber = 0;
            SETFONTCOLOR(7,127);
#ifdef WOLF_PCFX_FPS_ONSCREEN
            /* Hardware test builds: inside CRT overscan (4,1 is not). */
            PrintX=32; PrintY=24;
            VWB_Bar(28,22,56,12,bordercol);
#else
            PrintX=4; PrintY=1;
            VWB_Bar(0,0,50,10,bordercol);
#endif
            US_PrintSigned(fps);
            US_Print(" fps");
        }
#endif
        VW_UpdateScreen ();
    }

#ifndef REMDEBUG
#ifdef WOLF_PCFX_FPS_ONSCREEN
    /* Hardware test builds: frame time from the free-running interval timer
     * (1431818 Hz), averaged over the last 8 presented frames, so the reading
     * follows the renderer within ~0.15-0.4 s and is not quantised to 2 fps.
     * The original counter below averages over 35-tic (half second) windows
     * and rounds to even numbers, which reads as lagging when turning. */
    {
        static uint32_t fps_last_clk, fps_hist[8]; static unsigned fps_idx;
        uint32_t now = pcfx_get_clock_ticks(), sum = 0; unsigned k;
        fps_hist[fps_idx++ & 7u] = now - fps_last_clk;
        fps_last_clk = now;
        for (k = 0; k < 8; k++) sum += fps_hist[k];
        if (sum) fps = (int)((1431818u * 8u + sum / 2u) / sum);
    }
#else
    if (fpscounter)
    {
        fps_frames++;
        fps_time+=tics;

        if(fps_time>35)
        {
            fps_time-=35;
            fps=fps_frames<<1;
            fps_frames=0;
        }
    }
#endif
#endif
}
