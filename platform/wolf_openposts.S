/* wolf_openposts.S -- OpenPosts (src/wl_draw.c), with CalcHeightXY inlined,
 * in hand-scheduled V810 assembly. 2026-10 (c11).
 *
 * OpenPosts finishes every post the ray cast opened, once per post (about
 * 200 a frame): its height (CalcHeightXY on the intercepts the cast
 * recorded: two rounded fixed-point multiplies and a DIV), its texture page
 * (the wall picture from horizwall/vertwall, or the door-side picture), and
 * the post's span of wallheight[]. As C plus the asm CalcHeightXY it cost
 * about 260 cycles a post under pcfxemu, a third of it reloading globals
 * (gcc must assume the call could change them) and switching DRAM pages for
 * them, and branches stalled on flags. Here the frame's constants are in
 * registers, the height arithmetic is inline, and no branch follows the
 * instruction that set its flags.
 *
 * Exactly the C it replaces (kept in wl_draw.c under WOLF_OPENPOSTS_C):
 *   h = CalcHeightXY(icpt[p->x].x, icpt[p->x].y)
 *       gx = x - viewx, gy = y - viewy
 *       nx = FixedMul(gx, viewcos) - FixedMul(gy, viewsin)   (rounded)
 *       h  = heightnumerator / (nx < MINDIST ? MINDIST>>8 : nx >> 8)
 *   p->height = (int16_t)h
 *   unless POST_RESOLVED: wallpic from the post's hit/flags (see OpenPosts),
 *       p->u.source = g_pm_wallPage[wallpic] + tex
 *   wallheight[p->x .. p->x + p->width - 1] = p->height
 *
 * void OpenPosts_Loop(postrec_t *p, postrec_t *end, const posticpt_t *icpt)
 * Leaf. r20..r29 (saved) hold the frame's constants:
 *   r20 viewx  r21 viewy  r22 viewcos  r23 viewsin  r24 heightnumerator
 *   r25 0x8000 (rounding)  r26 horizwall  r27 vertwall  r28 g_pm_wallPage
 *   r29 wallheight   r1 icpt   r6 post   r7 end
 * MUL and DIV write r30.
 */
	.set	P_X,       0		/* postrec_t                               */
	.set	P_WIDTH,   2
	.set	P_HEIGHT,  4
	.set	P_FLAGS,   6
	.set	P_SOURCE,  8		/* u.source, or u.open.hit / u.open.tex    */
	.set	P_HIT,     8
	.set	P_TEX,     10
	.set	P_SIZE,    12

	.section .wolf_hot.OpenPostsLoop, "ax"
	.align	2
	.global	_OpenPosts_Loop
_OpenPosts_Loop:
	cmp	r7, r6
	nop
	bne	1f
	jmp	[r31]			/* no posts                                */
1:	addi	-40, sp, sp
	st.w	r20, 0[sp]
	st.w	r21, 4[sp]
	st.w	r22, 8[sp]
	st.w	r23, 12[sp]
	st.w	r24, 16[sp]
	st.w	r25, 20[sp]
	st.w	r26, 24[sp]
	st.w	r27, 28[sp]
	st.w	r28, 32[sp]
	st.w	r29, 36[sp]
	mov	r8, r1			/* icpt                                    */
	movhi	hi(_viewx), r0, r20
	ld.w	lo(_viewx)[r20], r20
	movhi	hi(_viewy), r0, r21
	ld.w	lo(_viewy)[r21], r21
	movhi	hi(_viewcos), r0, r22
	ld.w	lo(_viewcos)[r22], r22
	movhi	hi(_viewsin), r0, r23
	ld.w	lo(_viewsin)[r23], r23
	movhi	hi(_heightnumerator), r0, r24
	ld.w	lo(_heightnumerator)[r24], r24
	movhi	hi(_wallheight), r0, r29
	ld.w	lo(_wallheight)[r29], r29
	movhi	1, r0, r25
	addi	-0x8000, r25, r25	/* 0x8000                                  */
	movhi	hi(_horizwall), r0, r26
	movea	lo(_horizwall), r26, r26
	movhi	hi(_vertwall), r0, r27
	movea	lo(_vertwall), r27, r27
	movhi	hi(_g_pm_wallPage), r0, r28
	movea	lo(_g_pm_wallPage), r28, r28

.Lpost:
	ld.h	P_X[r6], r8		/* x                                       */
	ld.h	P_FLAGS[r6], r9		/* flags                                   */
	mov	r8, r10
	shl	3, r10
	add	r1, r10			/* &icpt[x]                                */
	ld.w	0[r10], r11		/* intercept x                             */
	ld.w	4[r10], r12		/* intercept y                             */
	sub	r20, r11		/* gx = x - viewx                          */
	sub	r21, r12		/* gy = y - viewy                          */
	mul	r22, r11		/* gx * viewcos                            */
	add	r25, r11		/* rounding add; CY on carry-out           */
	mov	r30, r13
	bnc	1f
	add	1, r13
1:	shr	16, r11
	shl	16, r13
	or	r13, r11		/* gxt                                     */
	mul	r23, r12		/* gy * viewsin                            */
	add	r25, r12
	mov	r30, r13
	bnc	1f
	add	1, r13
1:	shr	16, r12
	shl	16, r13
	or	r13, r12		/* gyt                                     */
	sub	r12, r11		/* nx = gxt - gyt                          */
	movea	22527, r0, r13		/* MINDIST - 1                             */
	cmp	r13, r11
	movea	88, r0, r12		/* MINDIST >> 8                            */
	ble	1f			/* nx < MINDIST: divide by 88              */
	mov	r11, r12
	sar	8, r12			/* nx >> 8                                 */
1:	mov	r24, r13
	div	r12, r13		/* heightnumerator / d                     */
	shl	16, r13
	sar	16, r13			/* (int16_t)                               */
	andi	4, r9, r14		/* POST_RESOLVED: doors set u.source      */
	st.h	r13, P_HEIGHT[r6]	/* p->height                               */
	bne	.Lfill

	/* texture page: wallpic from the hit tile, the face and POST_ADJDOOR */
	ld.h	P_HIT[r6], r15		/* hit (tile number, < 0x100)              */
	ld.h	P_TEX[r6], r16		/* tex (texture column offset)             */
	andi	1, r9, r17		/* POST_HORIZ                              */
	mov	r27, r18		/* vertwall                                */
	be	1f
	mov	r26, r18		/* horizwall                               */
1:	andi	0x40, r15, r19		/* BIT_WALL                                */
	mov	r15, r10
	be	.Lplain
	andi	2, r9, r19		/* POST_ADJDOOR                            */
	movea	-0x40, r15, r10		/* hit & ~BIT_WALL (bit 6 is set)          */
	bne	.Ladjdoor
.Lplain:
	shl	1, r10
	add	r18, r10
	ld.h	0[r10], r10		/* tab[...] (a word)                       */
	andi	0xffff, r10, r10
.Lpic:
	shl	2, r10
	add	r28, r10
	ld.w	0[r10], r10		/* g_pm_wallPage[wallpic]                  */
	add	r16, r10		/*  + tex                                  */
	st.w	r10, P_SOURCE[r6]

	/* wallheight[x .. x + width - 1] = height */
.Lfill:
	ld.h	P_WIDTH[r6], r14
	shl	1, r8
	add	r29, r8			/* &wallheight[x]                          */
.Lfill1:
	add	-1, r14
	st.h	r13, 0[r8]
	movea	2, r8, r8
	bgt	.Lfill1

	movea	P_SIZE, r6, r6
	cmp	r7, r6
	nop
	bne	.Lpost

	ld.w	0[sp], r20
	ld.w	4[sp], r21
	ld.w	8[sp], r22
	ld.w	12[sp], r23
	ld.w	16[sp], r24
	ld.w	20[sp], r25
	ld.w	24[sp], r26
	ld.w	28[sp], r27
	ld.w	32[sp], r28
	ld.w	36[sp], r29
	addi	40, sp, sp
	jmp	[r31]

	/* pushwall-adjacent door side: DOORWALL + (horizontal ? 2 : 3), with
	 * DOORWALL = PMSpriteStart - 8 */
.Ladjdoor:
	movhi	hi(_PMSpriteStart), r0, r10
	ld.h	lo(_PMSpriteStart)[r10], r10
	andi	0xffff, r10, r10	/* (word)                                  */
	cmp	0, r17
	nop
	be	1f
	add	-6, r10			/* horizontal: DOORWALL + 2                */
	br	.Lpic
1:	add	-5, r10			/* vertical:   DOORWALL + 3                */
	br	.Lpic
	.size	_OpenPosts_Loop, .-_OpenPosts_Loop
