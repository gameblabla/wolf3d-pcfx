/* wolf_hitwall.S -- HitVertWall / HitHorizWall with StartVertPost /
 * StartHorizPost inlined (src/wl_draw.c), in hand-scheduled V810 assembly.
 * 2026-10 (c11).
 *
 * The ray cast calls one of these for every column that ends on a plain
 * wall face: work out the texture column, and either widen the pending post
 * (same face, same texture column as the previous screen column) or open a
 * new one. While turning in place almost every column opens a post. As C
 * (HitXWall plus the noinline StartXPost it calls) an open cost ~200 cycles
 * under pcfxemu, much of it the V810 switching DRAM pages: g_cast, the post
 * list, s_postend, the intercept table and tilemap live on five different
 * 2 KB pages, and the C order visited them back and forth fourteen times.
 * Here each is visited once (g_cast, tilemap, s_postend, the record, the
 * intercepts), and no branch follows the instruction that set its flags.
 *
 * Exactly the C it replaces (kept in wl_draw.c under WOLF_HITWALL_C):
 *   texture = ((yi - texdelta) >> FIXED2TEXSHIFT(4)) & TEXTUREMASK(0xFC0)
 *     (HitHorizWall: from xi)
 *   vertical:   if xtilestep == -1: texture = 0xFC0 - texture, xi += TILEGLOBAL
 *   horizontal: if ytilestep == -1: yi += TILEGLOBAL, else texture = 0xFC0 - texture
 *   merge (lastside == 1 / 0, lastintercept == xt / yt, lasttilehit == th,
 *   lasttexture == texture): s_postend[-1].width++
 *   open: xintercept, yintercept, xtile / ytile, tilehit = the hit;
 *     lastside, lastintercept, lasttilehit, lasttexture = the post's;
 *     record {x = pixx, width 1, u.open.hit = th, u.open.tex = texture,
 *     flags = [POST_HORIZ |] (tilemap[xtile - xtilestep][yinttile] &
 *     BIT_DOOR ? POST_ADJDOOR : 0) -- horizontal: tilemap[xinttile]
 *     [ytile - ytilestep]}; s_icpt[pixx] = {xintercept, yintercept};
 *     s_postend++.
 * (yinttile / xinttile in the adjacent-door test are whatever the trace
 * last published -- the same stale read as the C, kept as it was.)
 *
 * C ABI (called from the asm cast loop and from the C pushwall handlers):
 *   void HitVertWall (fixed xi, fixed yi, int xt, unsigned th)
 *   void HitHorizWall(fixed xi, fixed yi, int yt, unsigned th)
 * Leaf; r6..r19 only.
 */
#include "wl_cast_offs.h"
#ifndef WOLF_HITWALL_C	/* the C reference build uses wl_draw.c's */

#define GC_XI     WOLF_CAST_OFF_XINTERCEPT
#define GC_YI     WOLF_CAST_OFF_YINTERCEPT
#define GC_XIT    WOLF_CAST_OFF_XINTTILE
#define GC_YIT    WOLF_CAST_OFF_YINTTILE
#define GC_PIXX   WOLF_CAST_OFF_PIXX
#define GC_LSIDE  WOLF_CAST_OFF_LASTSIDE
#define GC_LICPT  WOLF_CAST_OFF_LASTINTERCEPT
#define GC_LTEX   WOLF_CAST_OFF_LASTTEXTURE
#define GC_TH     WOLF_CAST_OFF_TILEHIT
#define GC_LTH    WOLF_CAST_OFF_LASTTILEHIT
#define GC_TEXD   WOLF_CAST_OFF_TEXDELTA
#define GC_XT     WOLF_CAST_OFF_XTILE
#define GC_YT     WOLF_CAST_OFF_YTILE
#define GC_XTS    WOLF_CAST_OFF_XTILESTEP
#define GC_YTS    WOLF_CAST_OFF_YTILESTEP

	.set	P_X,       0		/* postrec_t                               */
	.set	P_WIDTH,   2
	.set	P_FLAGS,   6
	.set	P_HIT,     8
	.set	P_TEX,     10
	.set	P_SIZE,    12
	.set	ICPT_BYTES, 2048	/* POSTICPT_BYTES: s_icpt = s_sprite - it  */

/* ---------------------------------------------------------------------------
 * c11 (second pass): one routine body for both faces. Each entry works out
 * what differs between the faces -- the texture column and its flip, the
 * intercept nudge, the adjacent-door tile -- and the shared part does the
 * merge test, the g_cast stores, the record and the intercepts. The two
 * entries share the cache lines of that part, which the ray cast's
 * working set needs more than the jump it costs.
 * Into .Lhw_common: r6 xi, r7 yi, r8 xt / yt, r9 th, r10 &g_cast,
 *   r11 &tilemap[adjacent tile], r12 side (1 vertical, 0 horizontal),
 *   r13 the record's flags so far (POST_HORIZ or 0), r17 texture,
 *   r19 &g_cast.xtile / &g_cast.ytile. */
	.section .wolf_hot.HitWall, "ax"
	.align	2
	.global	_HitVertWall
	.global	_HitHorizWall

_HitVertWall:				/* r6 xi, r7 yi, r8 xt, r9 th              */
	movhi	hi(_g_cast), r0, r10
	movea	lo(_g_cast), r10, r10
	ld.h	GC_TEXD[r10], r11	/* texdelta (word)                         */
	ld.h	GC_XTS[r10], r14	/* xtilestep                               */
	ld.w	GC_YIT[r10], r16	/* yinttile (adjacent-door test)           */
	andi	0xffff, r11, r11
	mov	r7, r17			/* texture from yi                         */
	sub	r11, r17
	sar	4, r17
	andi	0xfc0, r17, r17		/* texture                                 */
	cmp	-1, r14
	movea	0xfc0, r0, r18
	bne	1f
	sub	r17, r18
	mov	r18, r17		/* texture = TEXTUREMASK - texture         */
	movhi	1, r6, r6		/* xi += TILEGLOBAL                        */
1:	mov	r8, r11
	shl	16, r11
	sar	16, r11			/* (short) xt, as g_cast.xtile holds it    */
	sub	r14, r11
	shl	6, r11
	add	r16, r11		/* tilemap[xtile - xtilestep][yinttile]    */
	movhi	hi(_tilemap), r0, r15
	movea	lo(_tilemap), r15, r15
	add	r15, r11
	mov	1, r12			/* side                                    */
	mov	0, r13			/* flags: vertical                         */
	movea	GC_XT, r10, r19
	br	.Lhw_common

_HitHorizWall:				/* r6 xi, r7 yi, r8 yt, r9 th              */
	movhi	hi(_g_cast), r0, r10
	movea	lo(_g_cast), r10, r10
	ld.h	GC_TEXD[r10], r11	/* texdelta (word)                         */
	ld.h	GC_YTS[r10], r14	/* ytilestep                               */
	ld.w	GC_XIT[r10], r16	/* xinttile (adjacent-door test)           */
	andi	0xffff, r11, r11
	mov	r6, r17			/* texture from xi                         */
	sub	r11, r17
	sar	4, r17
	andi	0xfc0, r17, r17		/* texture                                 */
	cmp	-1, r14
	movea	0xfc0, r0, r18
	be	1f
	sub	r17, r18
	mov	r18, r17		/* texture = TEXTUREMASK - texture         */
	br	2f
1:	movhi	1, r7, r7		/* yi += TILEGLOBAL                        */
2:	mov	r8, r11
	shl	16, r11
	sar	16, r11			/* (short) yt, as g_cast.ytile holds it    */
	shl	6, r16
	add	r16, r11
	sub	r14, r11		/* tilemap[xinttile][ytile - ytilestep]    */
	movhi	hi(_tilemap), r0, r15
	movea	lo(_tilemap), r15, r15
	add	r15, r11
	mov	0, r12			/* side                                    */
	mov	1, r13			/* flags: POST_HORIZ                       */
	movea	GC_YT, r10, r19

	/* ---- both faces ---- */
.Lhw_common:
	ld.w	GC_LSIDE[r10], r14
	ld.w	GC_LICPT[r10], r15
	ld.h	GC_LTH[r10], r16	/* lasttilehit (word)                      */
	ld.w	GC_LTEX[r10], r18
	andi	0xffff, r16, r16
	cmp	r12, r14		/* lastside                                */
	mov	r17, r17
	bne	.Lhw_open
	cmp	r8, r15			/* lastintercept == xt/yt                  */
	mov	r17, r17
	bne	.Lhw_open
	cmp	r9, r16			/* lasttilehit == th                       */
	mov	r17, r17
	bne	.Lhw_open
	cmp	r17, r18		/* lasttexture == texture                  */
	movhi	hi(_s_postend), r0, r14	/* (r11 is the open path's)        */
	bne	.Lhw_open
	ld.w	lo(_s_postend)[r14], r11
	ld.h	P_WIDTH-P_SIZE[r11], r12
	add	1, r12
	st.h	r12, P_WIDTH-P_SIZE[r11] /* s_postend[-1].width++                */
	jmp	[r31]

.Lhw_open:
	/* g_cast: publish the hit, remember the post */
	ld.w	GC_PIXX[r10], r16	/* pixx                                    */
	st.w	r6, GC_XI[r10]
	st.w	r7, GC_YI[r10]
	st.h	r8, 0[r19]		/* xtile / ytile                           */
	st.h	r9, GC_TH[r10]		/* tilehit                                 */
	st.w	r12, GC_LSIDE[r10]	/* lastside                                */
	shl	16, r8
	sar	16, r8			/* (short): lastintercept = xtile / ytile  */
	st.w	r8, GC_LICPT[r10]
	st.h	r9, GC_LTH[r10]		/* lasttilehit = tilehit                   */
	st.w	r17, GC_LTEX[r10]	/* lasttexture                             */
	ld.b	0[r11], r11		/* adjacent tile (BIT_DOOR is bit 7: < 0)  */
	movhi	hi(_s_postend), r0, r14
	movhi	hi(_s_sprite), r0, r18
	ld.w	lo(_s_postend)[r14], r15 /* p                                      */
	ld.w	lo(_s_sprite)[r18], r18
	shr	31, r11
	shl	1, r11			/* POST_ADJDOOR or 0                       */
	or	r13, r11		/* | POST_HORIZ                            */
	movea	P_SIZE, r15, r12
	st.w	r12, lo(_s_postend)[r14] /* s_postend++                            */
	/* the record */
	mov	1, r12
	st.h	r16, P_X[r15]
	st.h	r12, P_WIDTH[r15]
	st.h	r11, P_FLAGS[r15]
	st.h	r9, P_HIT[r15]
	st.h	r17, P_TEX[r15]
	/* the intercepts, for OpenPosts' height */
	shl	3, r16
	add	r16, r18
	st.w	r6, -ICPT_BYTES[r18]
	st.w	r7, 4-ICPT_BYTES[r18]
	jmp	[r31]
	.size	_HitVertWall, .-_HitVertWall

#endif /* !WOLF_HITWALL_C */
