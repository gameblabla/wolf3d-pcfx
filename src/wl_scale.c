// WL_SCALE.C

#include "wl_def.h"
#include "pcfx_kram.h"
#include "pcfx_present.h"

#ifdef USE_SHADING
#include "wl_shade.h"
#endif


/*
=============================================================================

                              SPRITE DRAWING ROUTINES

=============================================================================
*/


/*
===================
=
= ScaleLine
=
= Reconstruct a sprite and draw it
=
= each vertical line of the shape has a pointer to segment data:
= 	end of segment pixel*2 (0 terminates line)
= 	top of virtual line with segment in proper place
=	start of segment pixel*2
=	<repeat>
=
===================
*/

/* PC-FX, PACKED transposed layout (see pcfx_kram.h): a sprite column
 * segment is one contiguous top-to-bottom run of texel sub-runs (each
 * ReadShort step's [startpix,endpix) starts exactly where the previous one
 * ended, so within a segment the emitted rows are gap-free). The whole
 * segment therefore streams PAIR words through one auto-increment cursor
 * run -- one out.h per TWO rows, half the KRAM writes of the old
 * one-fat-word-per-row loop, and one seek per SEGMENT instead of one per
 * texel sub-run.
 *
 * Only the segment's two edges can split a pair: an odd startpix shares
 * its word with the (already-drawn wall) pixel above, an odd end shares
 * with the wall pixel below. Those partner bytes are merged CPU-side via
 * FB_read_pair_at -- the HOT boundary primitive: it only touches KING's
 * separate read cursor, so the open streaming write run is undisturbed
 * and the merge costs just the read, not a full RMW reseek (at most 2 per
 * segment; interior pairs never pay it). Clip-to-0 and clip-to-viewheight
 * edges are even (viewheight is even) and cost nothing. */
void ScaleLine (int16_t x, int16_t toppix, fixed fracstep, byte *linesrc, byte *linecmds, byte *curshades)
{
    byte    *src;
    byte    col;
    int16_t start,end,top;
    int16_t startpix,endpix;
    fixed   frac;
    const uint32_t colbase = g_pcfx_fb_base + FB_XOFFSET(x);

    for (end = ReadShort(linecmds) >> 1; end; end = ReadShort(linecmds) >> 1)
    {
        unsigned pend = 0;    /* high (even-row) byte<<8 of the word in build */
        int      run_y = -1;  /* next row to emit; -1 = no run opened yet     */

        top = ReadShort(linecmds + 2);
        start = ReadShort(linecmds + 4) >> 1;

        frac = start * fracstep;

        endpix = (frac >> FRACBITS) + toppix;

        for (src = &linesrc[top + start]; start != end; start++, src++)
        {
            startpix = endpix;

            if (startpix >= viewheight)
                break;                          // off the bottom of the view area

            frac += fracstep;
            endpix = (frac >> FRACBITS) + toppix;

            if (endpix < 0)
                continue;                       // not into the view area

            if (startpix < 0)
                startpix = 0;                   // clip upper boundary

            if (endpix > viewheight)
                endpix = viewheight;            // clip lower boundary

#ifdef USE_SHADING
            if (curshades)
                col = curshades[*src];
            else
#endif
                col = *src;

            if (run_y < 0)
            {
                /* First visible sub-run of this segment: open the cursor
                 * run. An odd start splits a pair -- preserve the wall's
                 * even byte above via the hot read-only merge. */
                uint32_t wa = colbase + ((unsigned)startpix >> 1);
                run_y = startpix;
                if (startpix & 1)
                    pend = FB_read_pair_at(wa) & 0xFF00u;
                FB_at(wa, 1);
            }

            /* Emit rows [startpix, endpix) of solid col. run_y == startpix
             * here (sub-runs are contiguous). */
            while (run_y < endpix)
            {
                if (!(run_y & 1))
                    pend = (unsigned)col << 8;          /* even: open pair  */
                else
                    FB_put((unsigned short)(pend | col)); /* odd: close+write */
                run_y++;
            }
        }

        /* Segment end on an even row leaves its pair open: merge the wall's
         * odd byte below (the cursor already points at that word -- writes
         * are what advance it). */
        if (run_y > 0 && (run_y & 1))
        {
            uint16_t old = FB_read_pair_at(colbase + ((unsigned)run_y >> 1));
            FB_put((unsigned short)(pend | (old & 0x00FFu)));
        }

        linecmds += 6;                          // next segment list
    }
}


/* 2026-10 (c7): row-table sprite drawer, used by ScaleShape.
 *
 * ScaleLine above walks a segment TEXEL by texel: for every one of the up to
 * 64 texels it steps the fixed-point position, clips, fetches the colour and
 * runs the row loop -- even for texels that land on zero rows. A sprite
 * further away than mid-distance is shorter than 64 rows, so most of that
 * work drew nothing; a near sprite pays it once per texel on top of the rows.
 *
 * But every column of one sprite uses the SAME toppix and fracstep, so the
 * texel -> row mapping is the same for all of them. ScaleShape now works it
 * out once per sprite (BuildSpriteRows) and each column then walks ROWS:
 *
 *   edge[i]   = first row of texel i, clamped to [0, viewheight]
 *               (= ScaleLine's endpix for texel i-1, same clip);
 *   rowtex[r] = the texel that covers row r.
 *
 * A segment [start, end) covers rows [edge[start], edge[end]), and
 * each row gets the texel covering it -- exactly the rows and colours
 * ScaleLine produces (it never draws a row twice or leaves a gap: sub-runs
 * are contiguous and clipped to the same bounds). The KRAM side is
 * unchanged too: one cursor seek per segment, one pair word per two rows,
 * the same two edge merges, the same words in the same order. Only the CPU
 * work between the writes goes away. (One difference: a segment that lands
 * on no rows at all is skipped, where ScaleLine still opened it and, on an
 * odd row, wrote one word back with its own value.)
 *
 * Checked on the host against ScaleLine (both extracted verbatim from this
 * file, mock KRAM with the KING cursor semantics): every column of all 436
 * sprites at every scale 1..1024 and every 37th up to 8192, 18.7 million
 * column draws over random backgrounds, identical KRAM in every one.
 *
 * Valid while the per-texel edges are increasing and fit in int16, i.e.
 * 0 < scale <= SPR_FAST_MAXSCALE (64 * fracstep then stays below 2^31), and
 * while viewheight fits the row table; ScaleShape falls back to ScaleLine
 * otherwise (it never does in play: the 3D view is 240 rows). Every segment
 * of all 436 VSWAP sprites has 0 <= start < end <= 64 (checked over the
 * packed game data), so edge[] needs TEXTURESIZE + 1 entries. */
#define SPR_ROWTAB_MAX     256
#define SPR_FAST_MAXSCALE  8192

typedef struct {
    int16_t     edge[TEXTURESIZE + 1];   /* texel i -> its first row       */
    signed char rowtex[SPR_ROWTAB_MAX];  /* row -> the texel covering it   */
} __attribute__((aligned(4))) sprrows_t; /* else v810-gcc byte-accesses edge[] */

/* RAM: the heap and the stack are only ~3.7 KB apart in this build (see
 * wl_draw.c's sprite-column cache), so these 386 bytes are not BSS: they are
 * carved from the HEAD of id_vl.c's debug/automap scratch plane (screenBuffer,
 * 60 KB, used only by wl_debug.c; the sprite-column cache lives in its tail).
 * They are scratch, rebuilt for every sprite before use, so anything else
 * writing that plane between sprites is harmless. */
static sprrows_t *s_sprRows;

static inline __attribute__((always_inline)) sprrows_t *SpriteRows (void)
{
    if (!s_sprRows)    /* the plane links at an odd address: align */
        s_sprRows = (sprrows_t *)(((uintptr_t)screenBuffer + 15u) & ~(uintptr_t)15u);
    return s_sprRows;
}

/* c11: one pass. Each texel's rows are filled as its far edge is worked
 * out: rows [edge[i], edge[i+1]) get texel i. c7-c10 first worked out all
 * 65 edges, then walked the rows looking up each row's texel (for row r,
 * the i with edge[i] <= r < edge[i+1]). The edges never decrease (fracstep
 * > 0 and the clamp keeps the order), so that i is unique, texels with no
 * rows are skipped either way, and the two fill exactly the same rows of
 * rowtex[] with the same values; the edges are the same arithmetic. */
static void BuildSpriteRows (sprrows_t *const t, int16_t toppix, fixed fracstep)
{
    const int vh = viewheight;
    /* ScaleLine's (frac >> FRACBITS) + toppix, with toppix folded into the
     * fixed-point position: adding a whole number before an arithmetic
     * shift adds it after. In range here (see SPR_FAST_MAXSCALE), so no
     * int16 wrap either. */
    fixed        pos = (fixed)toppix * (1 << FRACBITS);
    int16_t     *ep = t->edge;
    signed char *rt;
    int          e, r, i;

    e = pos >> FRACBITS;
    r = (e < 0) ? 0 : (e > vh) ? vh : e;       /* edge[0] */
    *ep = (int16_t)r;
    rt = &t->rowtex[r];
    for (i = 0; i < TEXTURESIZE; i++)
    {
        pos += fracstep;
        e = pos >> FRACBITS;
        e = (e < 0) ? 0 : (e > vh) ? vh : e;   /* edge[i + 1] */
        *++ep = (int16_t)e;
        for (; r < e; r++)
            *rt++ = (signed char)i;
    }
}

/* ReadShort as one halfword load. ScaleShape only takes this path for a
 * column whose command list is halfword-aligned (checked per column; every
 * one in the shipped data is: all chunk lengths and dataofs are even and the
 * sprite arena is word-aligned), and the V810 is little-endian, so this is
 * the same value ReadShort assembles from two byte loads. */
typedef uint16_t __attribute__((may_alias)) spr_u16_t;

static inline __attribute__((always_inline)) uint16_t SprRead16 (const byte *p)
{
    return *(const spr_u16_t *)p;
}

/* FB_put for a value whose bits above 15 may be junk: out.h only drives the
 * low halfword, so the pair loop below can skip masking the high texel. */
static inline __attribute__((always_inline)) void SprPut (uint32_t w)
{
    __asm__ volatile ("out.h %0, 0x604[r0]" : : "r"(w));
}

/* Pair word for rows (r, r+1) from row-table entries p[0], p[1]: the even
 * row's texel in the high byte. stex is the same texels read sign-extended,
 * which only affects bits 16-31 (dropped by out.h). */
#define SPR_PAIR(p) ((((uint32_t)(int32_t)stex[(p)[0]]) << 8) | tex[(p)[1]])

static void ScaleLineRows (const sprrows_t *const t, int16_t x, byte *linesrc, byte *linecmds)
{
    const uint32_t colbase = g_pcfx_fb_base + FB_XOFFSET(x);
    int16_t end;

    for (end = SprRead16(linecmds) >> 1; end; end = SprRead16(linecmds) >> 1)
    {
        const int16_t top   = SprRead16(linecmds + 2);
        const int16_t start = SprRead16(linecmds + 4) >> 1;
        const int     y0    = t->edge[start];
        const int     y1    = t->edge[end];

        if (y0 < y1)
        {
            const byte        *const tex   = &linesrc[top];   /* texel i = tex[i] */
            const signed char *const stex  = (const signed char *)tex;
            const signed char *rt          = &t->rowtex[y0];
            const signed char *const rtend = &t->rowtex[y1 & ~1];
            const uint32_t     wa          = colbase + ((unsigned)y0 >> 1);

            if (y0 & 1)
            {
                /* Odd first row: its pair's even byte is the wall above. */
                const unsigned hi = FB_read_pair_at(wa) & 0xFF00u;
                FB_at(wa, 1);
                FB_put((unsigned short)(hi | tex[*rt++]));
            }
            else
                FB_at(wa, 1);

            /* Whole pairs, two per pass. rt is even here and rtend - rt is
             * even, so an odd PAIR count leaves exactly one pair over. */
            if ((rtend - rt) & 2)
            {
                SprPut(SPR_PAIR(rt));
                rt += 2;
            }
            while (rt != rtend)
            {
                SprPut(SPR_PAIR(rt));
                SprPut(SPR_PAIR(rt + 2));
                rt += 4;
            }

            if (y1 & 1)
            {
                /* Even last row: its pair's odd byte is the wall below (the
                 * cursor already points at that word). */
                const uint16_t old = FB_read_pair_at(colbase + ((unsigned)y1 >> 1));
                FB_put((unsigned short)(((unsigned)tex[*rt] << 8) | (old & 0x00FFu)));
            }
        }

        linecmds += 6;                          // next segment list
    }
}


/* c11: ScaleShape's column loop -- the occlusion test, the wall-cache mark
 * and ScaleLineRows -- is platform/wolf_sprite.S (ScaleShape_Loop). It gets
 * the sprite's constants in this frame block, and calls back here for the
 * row tables (on the first column drawn) and for ScaleLine (every column
 * when the row tables do not apply -- never in play -- or a column whose
 * command list is not halfword-aligned -- none in the shipped data). The C
 * loop in ScaleShape is the reference: build with -DWOLF_SCALESHAPE_C to
 * use it instead. */
typedef struct {
    const byte      *linesrc;   /*  0 the sprite's page                     */
    int              left;      /*  4 shape->leftpix                        */
    int              right;     /*  8 shape->rightpix                       */
    fixed            frac;      /* 12 at leftpix                            */
    fixed            fracstep;  /* 16                                       */
    int              actx;      /* 20                                       */
    int              x2;        /* 24 left edge of shape column leftpix     */
    int              height;    /* 28                                       */
    const byte      *keep;      /* 32 this frame's keep[]                   */
    wallcache_ent_t *wc;        /* 36 this frame's wall-cache page          */
    int              mark;      /* 40 mbot >= mtop                          */
    unsigned         mfirst;    /* 44                                       */
    unsigned         mlast;     /* 48                                       */
    int              toppix;    /* 52                                       */
    uint32_t         fbbase;    /* 56 g_pcfx_fb_base                        */
    byte            *lc;        /* 60 (the loop's: this shape column's list) */
    int              rows;      /* 64 row-table path possible               */
    byte            *curshades; /* 68 for ScaleLine (USE_SHADING builds)    */
    int              vw;        /* 72 (the loop's: viewwidth)               */
    const word      *pend;      /* 76 (the loop's: end of dataofs[])        */
} __attribute__((aligned(4))) ss_frame_t;   /* else v810-gcc byte-accesses it */

typedef char ss_frame_off_check[(__builtin_offsetof(ss_frame_t, linesrc) == 0 && __builtin_offsetof(ss_frame_t, left) == 4
    && __builtin_offsetof(ss_frame_t, right) == 8 && __builtin_offsetof(ss_frame_t, frac) == 12
    && __builtin_offsetof(ss_frame_t, fracstep) == 16 && __builtin_offsetof(ss_frame_t, actx) == 20
    && __builtin_offsetof(ss_frame_t, x2) == 24 && __builtin_offsetof(ss_frame_t, height) == 28
    && __builtin_offsetof(ss_frame_t, keep) == 32 && __builtin_offsetof(ss_frame_t, wc) == 36
    && __builtin_offsetof(ss_frame_t, mark) == 40 && __builtin_offsetof(ss_frame_t, mfirst) == 44
    && __builtin_offsetof(ss_frame_t, mlast) == 48 && __builtin_offsetof(ss_frame_t, toppix) == 52
    && __builtin_offsetof(ss_frame_t, fbbase) == 56 && __builtin_offsetof(ss_frame_t, lc) == 60
    && __builtin_offsetof(ss_frame_t, rows) == 64 && __builtin_offsetof(ss_frame_t, curshades) == 68
    && __builtin_offsetof(ss_frame_t, vw) == 72 && __builtin_offsetof(ss_frame_t, pend) == 76
    && __builtin_offsetof(sprrows_t, rowtex) == 130 && sizeof(wallcache_ent_t) == 8) ? 1 : -1];

void ScaleShape_Loop (ss_frame_t *f);                       /* wolf_sprite.S */

/* From ScaleShape_Loop: the row tables, on the sprite's first drawn column. */
sprrows_t *ScaleShape_BuildRows (const ss_frame_t *f)
{
    BuildSpriteRows(SpriteRows(), (int16_t)f->toppix, f->fracstep);
    return s_sprRows;
}

/* From ScaleShape_Loop: a column drawn by ScaleLine. */
void ScaleShape_LineCol (const ss_frame_t *f, int x, byte *linecmds)
{
    ScaleLine((int16_t)x, (int16_t)f->toppix, f->fracstep, (byte *)f->linesrc, linecmds, f->curshades);
}


/*
===================
=
= ScaleShape
=
= Draws a compiled shape at [scale] pixels high
=
===================
*/

/* The screen columns ScaleShape would draw for this sprite, with the shape
 * column used on each: records SPRSIG(shape, column, height) into sig[x], or
 * SPRSIG_MULTI when another sprite already claimed the column. Same loop and
 * same occlusion test as ScaleShape below, nothing drawn. (wl_draw.c's
 * SpriteSigPass, before DrawPosts.) */
void ScaleShapeColumns (int xcenter, int shapenum, int height, uint32_t *sig)
{
    int         i;
    compshape_t *shape;
    int16_t     scale;
    int16_t     x1,x2,actx;
    fixed       frac,fracstep;

    scale = height >> 3;
    if (!scale)
        return;

    shape = (compshape_t *)PM_GetSpritePage(shapenum);

    fracstep = FixedDiv(scale,TEXTURESIZE/2);
    frac = shape->leftpix * fracstep;
    actx = xcenter - scale;
    x2 = (frac >> FRACBITS) + actx;

    for (i = shape->leftpix; i <= shape->rightpix; i++)
    {
        x1 = x2;
        if (x1 >= viewwidth)
            break;
        frac += fracstep;
        x2 = (frac >> FRACBITS) + actx;
        if (x2 < 0)
            continue;
        if (x1 < 0)
            x1 = 0;
        if (x2 > viewwidth)
            x2 = viewwidth;
        while (x1 < x2)
        {
            if (wallheight[x1] < height)
            {
                uint32_t v = ((unsigned)shapenum < 1024u && (unsigned)height < 8192u)
                           ? SPRSIG(shapenum, i, height) : SPRSIG_MULTI;
                sig[x1] = (sig[x1] == SPRSIG_NONE) ? v : SPRSIG_MULTI;
            }
            x1++;
        }
    }
}

void ScaleShape (int xcenter, int shapenum, int height, uint32_t flags)
{
    int         i;
    compshape_t *shape;
    byte        *linesrc,*linecmds;
    byte        *curshades = NULL;
    int16_t     scale,toppix;
    int16_t     x1,x2,actx;
    fixed       frac,fracstep;
    int         rows;           /* row-table path: 0 = no, 1 = yes, tables not built yet, 2 = built */
    const byte      *keep;      /* this frame's keep[] (SpriteColumnKept)  */
    wallcache_ent_t *wc;        /* this frame's wall-cache page            */
    int         mtop, mbot;     /* sprite rows as the wall cache records them */
    unsigned    mfirst, mlast;

    scale = height >> 3;        // low three bits are fractional

    if (!scale)
        return;                 // too close or far away

    linesrc = PM_GetSpritePage(shapenum);
    shape = (compshape_t *)linesrc;

#ifdef USE_SHADING
    if (flags & FL_FULLBRIGHT)
        curshades = shadetable[0];
    else
        curshades = shadetable[GetShade(height)];
#endif

    fracstep = FixedDiv(scale,TEXTURESIZE/2);
    frac = shape->leftpix * fracstep;

    actx = xcenter - scale;
    toppix = centery - scale;

    /* Row tables (see BuildSpriteRows) are built on the first column that
     * is actually drawn, so a sprite hidden behind walls costs nothing. */
    rows = (scale > 0 && scale <= SPR_FAST_MAXSCALE && viewheight <= SPR_ROWTAB_MAX
            && curshades == NULL) ? 1 : 0;

    /* 2026-10 (c8): the per-column calls SpriteColumnKept(x) and
     * WallCacheMarkSpriteColumn(x, toppix, toppix + 2*scale - 1) are done
     * inline. Everything WallCacheMarkSpriteColumn computes from the row
     * range -- the clip to the view and the pair range -- is the same for
     * every column of the sprite, so it is worked out once here; per column
     * only the record update is left (its x check cannot fail: x1 <
     * viewwidth <= WV_SCREEN_WIDTH). */
    keep = SpriteKeepRow();
    wc   = WallCacheLivePage();
    mtop = toppix;
    mbot = toppix + 2 * scale - 1;
    if (mtop < 0) mtop = 0;
    if (mbot > viewheight - 1) mbot = viewheight - 1;
    mfirst = (unsigned)mtop >> 1;
    mlast  = (unsigned)mbot >> 1;

    x2 = (frac >> FRACBITS) + actx;

#ifndef WOLF_SCALESHAPE_C
    {
        ss_frame_t f;

        f.linesrc  = linesrc;
        f.left     = shape->leftpix;
        f.right    = shape->rightpix;
        f.frac     = frac;
        f.fracstep = fracstep;
        f.actx     = actx;
        f.x2       = x2;
        f.height   = height;
        f.keep     = keep;
        f.wc       = wc;
        f.mark     = (mbot >= mtop);
        f.mfirst   = mfirst;
        f.mlast    = mlast;
        f.toppix   = toppix;
        f.fbbase   = g_pcfx_fb_base;
        f.rows     = rows;
#ifdef WOLF_TEST_SCALELINE
        f.rows     = 0;     /* TEST BUILDS ONLY: every column through ScaleLine */
#endif
        f.curshades = curshades;
        ScaleShape_Loop(&f);
    }
#else

    for (i = shape->leftpix; i <= shape->rightpix; i++)
    {
        //
        // calculate edges of the shape
        //
        x1 = x2;

        if (x1 >= viewwidth)
            break;                // off the right side of the view area

        frac += fracstep;
        x2 = (frac >> FRACBITS) + actx;

        if (x2 < 0)
            continue;             // not into the view area

        if (x1 < 0)
            x1 = 0;               // clip left boundary

        if (x2 > viewwidth)
            x2 = viewwidth;       // clip right boundary

        while (x1 < x2)
        {
            /* Poll once per sprite column, not inside ScaleLine -- its
             * per-segment loop holds an open KING KRAM cursor run (see
             * pcfx_present.h contract). Between columns, no cursor/VRAM
             * stream is open. */
            pcfx_present_tick_column((unsigned)x1);

            if (wallheight[x1] < height && !keep[x1])
            {
                linecmds = &linesrc[shape->dataofs[i - shape->leftpix]];

                /* Sprite rows are [toppix, toppix + 2*scale - 1]: 64 texels
                 * at fracstep = scale/32 rows each (ScaleLine clips). Mark
                 * them in the wall cache (WallCacheMarkSpriteColumn, inline:
                 * widen a known column's non-zero pair range, set dirty). */
                if (mbot >= mtop)
                {
                    wallcache_ent_t *const ent = &wc[x1];
                    uint32_t st = ent->stamp;

                    if (st & 1u)
                    {
                        unsigned first = mfirst, last = mlast;
                        if (WALLCACHE_EXT_FIRST(st) < first) first = WALLCACHE_EXT_FIRST(st);
                        if (WALLCACHE_EXT_LAST(st)  > last)  last  = WALLCACHE_EXT_LAST(st);
                        st = (st & ~0xfffcu) | (last << 9) | (first << 2);
                    }
                    ent->stamp = st | WALLCACHE_DIRTY_BIT;
                }
                if (rows && !((uintptr_t)linecmds & 1u))
                {
                    if (rows == 1)
                    {
                        BuildSpriteRows(SpriteRows(), toppix, fracstep);
                        rows = 2;
                    }
                    ScaleLineRows (s_sprRows,x1,linesrc,linecmds);
                }
                else
                    ScaleLine (x1,toppix,fracstep,linesrc,linecmds,curshades);
            }

            x1++;
        }
    }
#endif
}


/*
===================
=
= SimpleScaleShape
=
= NO CLIPPING, height in pixels
=
= Draws a compiled shape at [scale] pixels high
=
===================
*/

void SimpleScaleShape (int xcenter, int shapenum, int height)
{
    int         i;
    compshape_t *shape;
    byte        *linesrc,*linecmds;
    int16_t     scale,toppix;
    int16_t     x1,x2,actx;
    fixed       frac,fracstep;

    scale = height >> 1;

    linesrc = PM_GetSpritePage(shapenum);
    shape = (compshape_t *)linesrc;

    fracstep = FixedDiv(scale,TEXTURESIZE/2);
    frac = shape->leftpix * fracstep;

    actx = xcenter - scale;
    toppix = centery - scale;

    x2 = (frac >> FRACBITS) + actx;

    for (i = shape->leftpix; i <= shape->rightpix; i++)
    {
        //
        // calculate edges of the shape
        //
        x1 = x2;

        frac += fracstep;
        x2 = (frac >> FRACBITS) + actx;

        while (x1 < x2)
        {
            linecmds = &linesrc[shape->dataofs[i - shape->leftpix]];

            ScaleLine (x1,toppix,fracstep,linesrc,linecmds,NULL);

            x1++;
        }
    }
}

#ifdef USE_DIR3DSPR

/*
===================
=
= Scale3DShape
=
= Draws a compiled 3D shape at [scale1] pixels high
=
===================
*/

void Scale3DShape (visobj_t *sprite, int x1, int x2, fixed ny1, fixed ny2, fixed nx1, fixed nx2)
{
    int         i;
    compshape_t *shape;
    byte        *linesrc,*linecmds;
    byte        *curshades;
    int16_t     scale1,toppix;
    int16_t     dx,len,slinex;
    int16_t     xpos[TEXTURESIZE + 1];
    fixed       height,dheight,height1,height2;
    fixed       fracstep;
    fixed       dxx,dzz;
    fixed       dxa,dza;

    linesrc = PM_GetSpritePage(sprite->shapenum);
    shape = (compshape_t *)linesrc;

    len = shape->rightpix - shape->leftpix + 1;

    if (!len)
        return;

    dxx = (ny2 - ny1) << 8;
    dzz = (nx2 - nx1) << 8;

    ny1 += dxx >> 9;
    nx1 += dzz >> 9;

    dxa = -(dxx >> 1);
    dza = -(dzz >> 1);
    dxx >>= TEXTURESHIFT;
    dzz >>= TEXTURESHIFT;
    dxa += shape->leftpix * dxx;
    dza += shape->leftpix * dzz;

    xpos[0] = (ny1 + (dxa >> 8)) * scale / (nx1 + (dza >> 8)) + centerx;
    height1 = heightnumerator / ((nx1 + (dza >> 8)) >> 8);
    height = (((fixed)height1) << 12) + 2048;

    for (i = 1; i <= len; i++)
    {
        dxa += dxx;
        dza += dzz;
        xpos[i] = (ny1 + (dxa >> 8)) * scale / (nx1 + (dza >> 8)) + centerx;

        if (xpos[i - 1] > viewwidth)
            break;
    }

    len = i - 1;
    dx = xpos[len] - xpos[0];

    if (!dx)
        return;

    height2 = heightnumerator / ((nx1 + (dza >> 8)) >> 8);
    dheight = (((fixed)height2 - (fixed)height1) << 12) / (fixed)dx;

    if (x2 > viewwidth)
        x2 = viewwidth;

    for (i = 0; i < len; i++)
    {
        for (slinex = xpos[i]; slinex < xpos[i + 1] && slinex < x2; slinex++)
        {
            height += dheight;

            if (slinex < 0)
                continue;

            scale1 = height >> 15;

            if (!scale1)
                continue;

            if (wallheight[slinex] < (height >> 12))
            {
#ifdef USE_SHADING
                if (sprite->flags & FL_FULLBRIGHT)
                    curshades = shadetable[0];
                else
                    curshades = shadetable[GetShade(scale1 << 3)];
#endif
                fracstep = FixedDiv(scale1,TEXTURESIZE/2);
                toppix = centery - scale1;

                linecmds = &linesrc[shape->dataofs[i]];

                WallCacheMarkSpriteColumn(slinex, toppix, toppix + 2 * scale1 - 1);
                ScaleLine (slinex,toppix,fracstep,linesrc,linecmds,curshades);
            }
        }
    }
}


/*
========================
=
= Transform3DShape
=
========================
*/

void Transform3DShape (visobj_t *sprite)
{
    #define SIZEADD 1024

    fixed nx1,nx2,ny1,ny2;
    int   viewx1,viewx2;
    fixed diradd;
    fixed gy1,gy2,gx,gyt1,gyt2,gxt;
    fixed gx1,gx2,gy,gxt1,gxt2,gyt;

    //
    // the following values for "diradd" aren't optimized yet
    // if you have problems with sprites being visible through wall edges
    // where they shouldn't, you can try to adjust these values and SIZEADD
    //
    switch (sprite->flags & FL_DIR_POS_MASK)
    {
        case FL_DIR_POS_FW: diradd = 0x7ff0 + 0x8000; break;
        case FL_DIR_POS_BW: diradd = -0x7ff0 + 0x8000; break;
        case FL_DIR_POS_MID: diradd = 0x8000; break;

        default:
            Quit ("Bad 3D sprite dir at %dx%d (shapenum = %d)",sprite->tilex,sprite->tiley,sprite->shapenum);
    }

    if (sprite->flags & FL_DIR_VERT_FLAG)
    {
        //
        // translate point to view centered coordinates
        //
        gy1 = (((fixed)sprite->tiley) << TILESHIFT) + 0x8000 - viewy - 0x8000L - SIZEADD;
        gy2 = gy1 + 0x10000L + (2 * SIZEADD);
        gx = (((fixed)sprite->tilex) << TILESHIFT) + diradd - viewx;

        //
        // calculate nx
        //
        gxt = FixedMul(gx,viewcos);
        gyt1 = FixedMul(gy1,viewsin);
        gyt2 = FixedMul(gy2,viewsin);
        nx1 = gxt - gyt1;
        nx2 = gxt - gyt2;

        //
        // calculate ny
        //
        gxt = FixedMul(gx,viewsin);
        gyt1 = FixedMul(gy1,viewcos);
        gyt2 = FixedMul(gy2,viewcos);
        ny1 = gyt1 + gxt;
        ny2 = gyt2 + gxt;
    }
    else
    {

        //
        // translate point to view centered coordinates
        //
        gx1 = (((fixed)sprite->tilex) << TILESHIFT) + 0x8000 - viewx - 0x8000L - SIZEADD;
        gx2 = gx1 + 0x10000L + (2 * SIZEADD);
        gy = (((fixed)sprite->tiley) << TILESHIFT) + diradd - viewy;

        //
        // calculate nx
        //
        gxt1 = FixedMul(gx1,viewcos);
        gxt2 = FixedMul(gx2,viewcos);
        gyt = FixedMul(gy,viewsin);
        nx1 = gxt1 - gyt;
        nx2 = gxt2 - gyt;

        //
        // calculate ny
        //
        gxt1 = FixedMul(gx1,viewsin);
        gxt2 = FixedMul(gx2,viewsin);
        gyt = FixedMul(gy,viewcos);
        ny1 = gyt + gxt1;
        ny2 = gyt + gxt2;
    }

    if (nx1 < 0 || nx2 < 0)
        return;              // TODO: Clip on viewplane

    //
    // calculate perspective ratio
    //
    if (nx1 >= 0 && nx1 <= 1792) nx1 = 1792;
    if (nx1 < 0 && nx1 >= -1792) nx1 = -1792;
    if (nx2 >= 0 && nx2 <= 1792) nx2 = 1792;
    if (nx2 < 0 && nx2 >= -1792) nx2 = -1792;

    viewx1 = (int)(centerx + ny1 * scale / nx1);
    viewx2 = (int)(centerx + ny2 * scale / nx2);

    if (viewx2 < viewx1)
        Scale3DShape (sprite,viewx2,viewx1,ny2,ny1,nx2,nx1);
    else
        Scale3DShape (sprite,viewx1,viewx2,ny1,ny2,nx1,nx2);
}

#endif
