/* wolf_sprite.S -- ScaleShape's column loop (src/wl_scale.c), with
 * ScaleLineRows inlined, in hand-scheduled V810 assembly. 2026-10 (c11).
 *
 * Per sprite, ScaleShape (C) works out the constants (the shape page, the
 * fixed-point column step, the wall-cache row range) and passes them in an
 * ss_frame_t; this walks the shape's columns and the screen columns each
 * covers, as the C loop does. As C the loop spent most of its instructions
 * outside the pixel writes: gcc spilled the per-sprite values to the stack
 * and reloaded them per column and per segment, and most branches followed
 * the instruction that set their flags. Here the sprite's state is in
 * r20..r29, the per-segment set-up is a straight run, and no branch follows
 * its flag-setting instruction. The pixel-pair loop is the C one's: two
 * pair words per pass, one out.h each.
 *
 * Exactly the C it replaces (ScaleShape's loop and ScaleLineRows, kept in
 * wl_scale.c; -DWOLF_SCALESHAPE_C uses them for every sprite):
 *   for (i = leftpix; i <= rightpix; i++)
 *     x1 = x2; if (x1 >= viewwidth) break;
 *     frac += fracstep; x2 = (int16)((frac >> 16) + actx);
 *     if (x2 < 0) continue; clamp x1 >= 0, x2 <= viewwidth;
 *     while (x1 < x2)
 *       pcfx_present_tick_column(x1);
 *       if (wallheight[x1] < height && !keep[x1])
 *         linecmds = linesrc + dataofs[i - leftpix];
 *         if (mbot >= mtop) mark wc[x1] (WallCacheMarkSpriteColumn's body);
 *         if (rows && linecmds is halfword-aligned)
 *           row tables built on the first such column; ScaleLineRows;
 *         else ScaleLine (ScaleShape_LineCol);
 *       x1++;
 * ScaleLineRows: per segment (end, top, start), rows edge[start] ..
 * edge[end] - 1 get rowtex[]'s texels, two rows per pair word; an odd
 * first row and an even last row merge with the pixel already in KRAM.
 * Same KING register accesses in the same order: read cursor, read, write
 * cursor, the words.
 *
 * void ScaleShape_Loop(ss_frame_t *f)
 * Registers across the loop (callee-saved: it calls the present poll and
 * two C helpers):
 *   r20 x1   r21 x2   r22 &dataofs[i - leftpix]   r23 frac   r24 linesrc
 *   r25 wallheight
 *   r26 keep   r27 wall-cache page   r28 f   r29 row tables (0: not built)
 * In a drawn column: r18 colbase, r19 command list, r30 0x8003FFFF and
 * r1 0x40000 (the cursor word's address mask and +1 increment), r9 14.
 */
	.set	F_LINESRC,   0
	.set	F_LEFT,      4
	.set	F_RIGHT,     8
	.set	F_FRAC,     12
	.set	F_FRACSTEP, 16
	.set	F_ACTX,     20
	.set	F_X2,       24
	.set	F_HEIGHT,   28
	.set	F_KEEP,     32
	.set	F_WC,       36
	.set	F_MARK,     40
	.set	F_MFIRST,   44
	.set	F_MLAST,    48
	.set	F_TOPPIX,   52
	.set	F_FB,       56
	.set	F_LC,       60
	.set	F_ROWS,     64
	.set	F_VW,       72		/* (the loop's) viewwidth                  */
	.set	F_PEND,     76		/* (the loop's) &dataofs[rightpix - leftpix + 1] */

	.set	ROWTEX,    130		/* sprrows_t: rowtex[] after edge[65]      */
	.set	DATAOFS,     4		/* compshape_t: dataofs[] after left/right */
	.set	KRAMRA,     12		/* KING registers                          */
	.set	KRAMWA,     13
	.set	KRAMWD,     14

	.section .text.ScaleShape_Loop, "ax"
	.align	2
	.global	_ScaleShape_Loop
_ScaleShape_Loop:
	addi	-48, sp, sp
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
	st.w	lp, 40[sp]
	mov	r6, r28
	ld.w	F_LINESRC[r28], r24
	ld.w	F_LEFT[r28], r10
	ld.w	F_RIGHT[r28], r11
	movhi	hi(_viewwidth), r0, r12
	ld.w	lo(_viewwidth)[r12], r12
	movea	DATAOFS, r24, r22	/* &dataofs[0]: shape column leftpix       */
	sub	r10, r11
	add	1, r11
	shl	1, r11
	add	r22, r11		/* one past shape column rightpix          */
	st.w	r11, F_PEND[r28]
	st.w	r12, F_VW[r28]
	ld.w	F_FRAC[r28], r23
	ld.w	F_X2[r28], r21
	ld.w	F_KEEP[r28], r26
	ld.w	F_WC[r28], r27
	movhi	hi(_wallheight), r0, r25
	ld.w	lo(_wallheight)[r25], r25
	mov	0, r29

	/* ---- per shape column ---------------------------------------------- */
.Lshape:
	ld.w	F_PEND[r28], r10
	ld.w	F_VW[r28], r11
	cmp	r10, r22
	mov	r21, r20		/* x1 = x2                                 */
	bge	.Ldone			/* i > rightpix                            */
	cmp	r11, r20
	ld.w	F_FRACSTEP[r28], r12
	bge	.Ldone			/* x1 >= viewwidth: off the right side     */
	ld.w	F_ACTX[r28], r13
	add	r12, r23		/* frac += fracstep                        */
	mov	r23, r21
	sar	16, r21
	add	r13, r21
	shl	16, r21
	sar	16, r21			/* x2 = (int16)((frac >> 16) + actx)       */
	ld.h	0[r22], r16		/* dataofs[i - leftpix]                    */
	blt	.Lnexti			/* x2 < 0: not into the view area          */
	cmp	0, r20
	nop
	bge	1f
	mov	0, r20			/* clip left                               */
1:	cmp	r11, r21
	nop
	ble	1f
	mov	r11, r21		/* clip right                              */
1:	andi	0xffff, r16, r16
	add	r24, r16
	st.w	r16, F_LC[r28]		/* linecmds = &linesrc[dataofs[i - left]] */
	cmp	r21, r20
	nop
	bge	.Lnexti

	/* ---- per screen column x1 ------------------------------------------- */
.Lcol:
	/* pcfx_present_tick_column(x1) */
	andi	7, r20, r10
	movhi	hi(_g_pcfx_present_pend), r0, r11
	bne	.Lnotick
	ld.w	lo(_g_pcfx_present_pend)[r11], r11
	movhi	hi(_g_pcfx_rainbow_pend), r0, r12
	ld.w	lo(_g_pcfx_rainbow_pend)[r12], r12
	or	r12, r11
	nop
	be	.Lnotick
	jal	_pcfx_present_poll_col	/* pend test done (platform/wolf_poll.S) */
.Lnotick:
	mov	r20, r10
	shl	1, r10
	add	r25, r10
	ld.h	0[r10], r10		/* wallheight[x1]                          */
	ld.w	F_HEIGHT[r28], r11
	mov	r26, r12
	add	r20, r12
	cmp	r11, r10
	ld.b	0[r12], r12		/* keep[x1]                                */
	bge	.Lnextx			/* the wall is in front                    */
	cmp	0, r12
	ld.w	F_MARK[r28], r13
	bne	.Lnextx			/* the column's sprite pixels are right    */
	ld.w	F_LC[r28], r19		/* linecmds                                */
	cmp	0, r13
	mov	r20, r14
	be	.Lnomark
	/* mark the wall-cache record: widen a known column's pair range to
	 * [mfirst, mlast], set the dirty bit */
	shl	3, r14
	add	r27, r14		/* ent = &wc[x1]                           */
	ld.w	4[r14], r15		/* stamp                                   */
	ld.w	F_MFIRST[r28], r16
	ld.w	F_MLAST[r28], r17
	andi	1, r15, r10
	mov	r15, r11
	be	.Ldirty
	shr	2, r11
	andi	0x7f, r11, r11		/* EXT_FIRST(stamp)                        */
	cmp	r16, r11
	mov	r15, r12
	bnl	1f
	mov	r11, r16		/* first = EXT_FIRST                       */
1:	shr	9, r12
	andi	0x7f, r12, r12		/* EXT_LAST(stamp)                         */
	cmp	r17, r12
	movhi	0xffff, r0, r13
	bnh	1f
	mov	r12, r17		/* last = EXT_LAST                         */
1:	movea	3, r13, r13		/* ~0xfffc                                 */
	and	r13, r15
	shl	9, r17
	shl	2, r16
	or	r17, r15
	or	r16, r15
.Ldirty:
	ori	2, r15, r15
	st.w	r15, 4[r14]
.Lnomark:
	ld.w	F_ROWS[r28], r11
	andi	1, r19, r10
	mov	r28, r6
	bne	.Lline			/* odd list address: ScaleLine             */
	cmp	0, r11
	nop
	be	.Lline			/* no row tables for this sprite: ScaleLine */
	cmp	0, r29
	nop
	bne	.Lrows
	jal	_ScaleShape_BuildRows	/* first column drawn: the row tables      */
	mov	r10, r29
	ld.w	F_LC[r28], r19
.Lrows:
	ld.w	F_FB[r28], r18
	mov	r20, r10
	shl	8, r10
	add	r10, r18		/* colbase = fbbase + x1 * 256             */
	movhi	0x8004, r0, r30
	movea	-1, r30, r30		/* 0x8003FFFF: page bit + word address     */
	movhi	4, r0, r1		/* increment +1 in the cursor word         */

	/* ---- ScaleLineRows: per segment ------------------------------------ */
.Lseg:
	ld.h	0[r19], r10		/* end << 1                                */
	ld.h	2[r19], r11		/* top (int16)                             */
	ld.h	4[r19], r12		/* start << 1                              */
	add	r24, r11		/* tex = linesrc + top                     */
	andi	0xfffe, r12, r12
	add	r29, r12		/* &edge[start]                            */
	andi	0xfffe, r10, r10	/* 2 * end; 0 ends the list                */
	movea	6, r19, r19		/* next segment                            */
	be	.Lnextx
	add	r29, r10		/* &edge[end]                              */
	ld.h	0[r12], r15		/* y0                                      */
	ld.h	0[r10], r14		/* y1                                      */
	movea	ROWTEX, r29, r16
	cmp	r14, r15
	mov	r15, r13
	bge	.Lseg			/* covers no rows                          */
	add	r15, r16		/* rt = &rowtex[y0]                        */
	shr	1, r13
	add	r18, r13		/* wa = colbase + (y0 >> 1)                */
	and	r30, r13
	or	r1, r13			/* cursor word                             */
	mov	-2, r17
	and	r14, r17
	add	r29, r17
	movea	ROWTEX, r17, r17	/* rtend = &rowtex[y1 & ~1]                */
	andi	1, r15, r10
	mov	KRAMWD, r9
	be	.Leven
	/* odd first row: its pair's even byte is the pixel above */
	mov	KRAMRA, r10
	out.h	r10, 0x600[r0]
	out.w	r13, 0x604[r0]
	out.h	r9, 0x600[r0]
	in.h	0x604[r0], r12		/* the pair word                           */
	mov	KRAMWA, r10
	out.h	r10, 0x600[r0]
	out.w	r13, 0x604[r0]
	out.h	r9, 0x600[r0]
	ld.b	0[r16], r10
	movea	-256, r0, r15
	and	r15, r12		/* its high byte                           */
	add	r11, r10
	ld.b	0[r10], r10
	andi	0xff, r10, r10
	or	r10, r12
	out.h	r12, 0x604[r0]
	movea	1, r16, r16		/* rt++                                    */
	br	.Lpairs
.Leven:
	mov	KRAMWA, r10
	out.h	r10, 0x600[r0]
	out.w	r13, 0x604[r0]
	out.h	r9, 0x600[r0]
.Lpairs:
	/* whole pairs: rtend - rt is even; an odd pair count leaves one over */
	mov	r17, r10
	sub	r16, r10
	andi	2, r10, r10
	nop
	be	.Lpairs2
	ld.b	0[r16], r10
	ld.b	1[r16], r12
	add	r11, r10
	add	r11, r12
	ld.b	0[r10], r10
	ld.b	0[r12], r12
	shl	8, r10
	andi	0xff, r12, r12
	or	r12, r10
	movea	2, r16, r16
	out.h	r10, 0x604[r0]
.Lpairs2:
	cmp	r17, r16
	nop
	be	.Llast
.Lp2:
	ld.b	0[r16], r10
	ld.b	1[r16], r12
	ld.b	2[r16], r13
	ld.b	3[r16], r15
	add	r11, r10
	add	r11, r12
	add	r11, r13
	add	r11, r15
	ld.b	0[r10], r10
	ld.b	0[r12], r12
	ld.b	0[r13], r13
	ld.b	0[r15], r15
	shl	8, r10
	andi	0xff, r12, r12
	or	r12, r10		/* even row's texel high, odd row's low    */
	out.h	r10, 0x604[r0]
	shl	8, r13
	andi	0xff, r15, r15
	or	r15, r13
	movea	4, r16, r16
	cmp	r17, r16
	out.h	r13, 0x604[r0]
	bne	.Lp2
.Llast:
	andi	1, r14, r12
	mov	r14, r13
	be	.Lseg
	/* even last row: its pair's odd byte is the pixel below (the write
	 * cursor already points at that word) */
	shr	1, r13
	add	r18, r13		/* colbase + (y1 >> 1)                     */
	and	r30, r13
	or	r1, r13
	mov	KRAMRA, r10
	out.h	r10, 0x600[r0]
	out.w	r13, 0x604[r0]
	out.h	r9, 0x600[r0]
	in.h	0x604[r0], r12
	ld.b	0[r16], r10		/* *rt (rt == rtend)                       */
	andi	0xff, r12, r12
	add	r11, r10
	ld.b	0[r10], r10
	shl	8, r10
	or	r12, r10
	out.h	r10, 0x604[r0]
	br	.Lseg

	/* ---- next screen column, next shape column ------------------------- */
.Lnextx:
	add	1, r20
	cmp	r21, r20
	nop
	blt	.Lcol
.Lnexti:
	movea	2, r22, r22		/* i++                                     */
	br	.Lshape

.Lline:
	mov	r20, r7			/* (r6 = f)                                */
	mov	r19, r8
	jal	_ScaleShape_LineCol
	br	.Lnextx

.Ldone:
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
	ld.w	40[sp], lp
	addi	48, sp, sp
	jmp	[r31]
	.size	_ScaleShape_Loop, .-_ScaleShape_Loop
