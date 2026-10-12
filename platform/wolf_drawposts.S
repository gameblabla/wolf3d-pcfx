/* wolf_drawposts.S -- DrawPosts' post and column loops (src/wl_draw.c), in
 * hand-scheduled V810 assembly. 2026-10 (c11).
 *
 * WHY. As C this was the renderer's fourth most expensive routine (10% of the
 * cycles while turning in place under pcfxemu). gcc could not keep its state
 * in registers: every post and every redrawn column it reloaded its per-frame
 * constants from the stack, and each of those loads switched the V810's open
 * 2 KB DRAM page away from the wall-cache record or the keep[] row it was
 * working on and back again (+3 cycles a switch), and almost every compare
 * sat right before the branch reading its flags (+2 cycles). Here the whole
 * loop state lives in r20..r30 and r1, the callees it uses most --
 * ScalePost_ClearOld, ScalePost_BuildTab and ScalePost_Blast, all in
 * wolf_scalepost.S -- are known to touch only r6..r19, and each flag-setting
 * instruction has a flag-neutral one between it and its branch.
 *
 * WHAT. Exactly the C loop it replaces (kept in wl_draw.c under
 * WOLF_DRAWPOSTS_C as the reference): the same memory writes (keep[], the
 * wall-cache record) and the same KRAM writes, in the same order, for every
 * post. Per post:
 *   - the present poll on every eighth column (pcfx_present_tick_column);
 *   - h8 = height >> 3; toprow = max(cy - h8, 0); botrow = min(cy + h8 - 1,
 *     vh - 1); the post is empty (draws nothing) exactly when h8 < 1;
 *   - stamp = (u16)height << 16 | nlast << 9 | nfirst << 2 | 1 with
 *     nfirst/nlast = toprow>>1 / botrow>>1 (0x7f / 0 for an empty post);
 *   - per column: skip it when its record matches (same source, same stamp);
 *     skip it when a sprite column is being kept over an unchanged wall;
 *     else keep[] = 0, ScalePost_ClearOld, store the record, and for a
 *     non-empty post seek the cursor to pair nlast (increment -1) and draw:
 *     the first redrawn column of the post builds it (row table, or
 *     ScalePost_BuildSlow when there is none yet), later ones replay it with
 *     ScalePost_Blast.
 * The cursor address is computed once per post and stepped by one column
 * (256 words) per column: the buffers are at KRAM words 0 and 0x30000, so
 * pair word col0 + nlast never carries out of the 18-bit address field.
 *
 * void DrawPosts_Loop(const postrec_t *p, const dp_frame_t *f)
 * dp_frame_t (wl_draw.c): per-frame constants, read once per post.
 *
 * Registers (callee-saved r20..r29 hold what must survive the C calls --
 * pcfx_present_poll between posts, ScalePost_BuildSlow on a height's first
 * use; r30 and r1 are saved around those calls):
 *   r20 wall-cache record    r21 &keep[column]      r22 col0 (pair 0 of column)
 *   r23 cursor word (KRAMWA) r24 src (texture col)  r25 stamp
 *   r26 nwords               r27 draw mode: 1 = empty post; tab + 2 = not
 *                                built yet (row table tab, 0 if none: tables
 *                                are 4-byte aligned, so bit 1 marks it);
 *                                else = the replay buffer (Blast)
 *   r28 post record          r29 dp_frame_t         r30 columns left
 *   r1  build destination: s_postbuf if the post is wider than one column,
 *       else 0 (worked out per post, with the row table, while the post's
 *       record and the frame block are the open DRAM pages)
 * The record stores for a redrawn column are done before keep[] and
 * ClearOld, while the record's page is still open from its loads (ClearOld
 * reads only its arguments, so the order of these writes changes nothing).
 */
	.set	F_END,      0
	.set	F_CACHE,    4
	.set	F_FB,       8
	.set	F_KEEP,     12
	.set	F_VHM1,     16
	.set	F_CY,       20
	.set	F_WALLTAB,  24
	.set	F_POSTBUF,  28

	.set	POST_SIZE,  12		/* sizeof(postrec_t) */

	.section .wolf_hot.DrawPostsLoop, "ax"
	.align	2
	.global	_DrawPosts_Loop
_DrawPosts_Loop:
	addi	-60, sp, sp
	st.w	r20, 16[sp]
	st.w	r21, 20[sp]
	st.w	r22, 24[sp]
	st.w	r23, 28[sp]
	st.w	r24, 32[sp]
	st.w	r25, 36[sp]
	st.w	r26, 40[sp]
	st.w	r27, 44[sp]
	st.w	r28, 48[sp]
	st.w	r29, 52[sp]
	st.w	lp, 56[sp]
	mov	r6, r28
	mov	r7, r29
	ld.w	F_END[r29], r10
	cmp	r10, r28
	nop
	be	.Ldone

	/* ---- per post ------------------------------------------------------ */
.Lpost:
	/* pcfx_present_tick_column(p->x): poll on every eighth column when a
	 * flip or a RAINBOW re-arm is pending (wl_draw.c / pcfx_present.h) */
	ld.h	0[r28], r10		/* px                                     */
	movhi	hi(_g_pcfx_present_pend), r0, r11
	andi	7, r10, r13
	movhi	hi(_g_pcfx_rainbow_pend), r0, r12
	bne	.Lnotick
	ld.w	lo(_g_pcfx_present_pend)[r11], r11
	ld.w	lo(_g_pcfx_rainbow_pend)[r12], r12
	or	r12, r11
	nop
	be	.Lnotick
	jal	_pcfx_present_poll_col	/* pend test done (platform/wolf_poll.S) */
	ld.h	0[r28], r10		/* px (r10 was the poll's)                */
.Lnotick:
	ld.h	4[r28], r11		/* height (signed)                        */
	ld.w	8[r28], r24		/* src                                    */
	ld.h	2[r28], r30		/* width: columns to walk                 */
	ld.w	F_CACHE[r29], r20
	ld.w	F_FB[r29], r22
	ld.w	F_KEEP[r29], r21
	ld.w	F_CY[r29], r12
	ld.w	F_VHM1[r29], r13
	ld.w	F_POSTBUF[r29], r1
	ld.w	F_WALLTAB[r29], r19
	mov	r11, r14
	sar	3, r14			/* h8                                     */
	mov	r10, r15
	shl	3, r15
	add	r15, r20		/* record = pagecache + px                */
	add	r10, r21		/* &keep[px]                              */
	shl	8, r10
	add	r10, r22		/* col0 = fbbase + px * 256               */
	cmp	1, r30
	mov	r11, r25
	bgt	1f
	mov	0, r1			/* one column: KRAM only, no replay copy  */
1:	shl	16, r25			/* (u16)height << 16                      */
	cmp	0, r14
	mov	r12, r16
	ble	.Lempty			/* h8 < 1: the post covers no row         */
	sub	r14, r16		/* toprow = cy - h8                       */
	mov	r12, r17
	add	r14, r17
	add	-1, r17			/* botrow = cy + h8 - 1                   */
	mov	r16, r18
	sar	31, r18
	not	r18, r18
	and	r18, r16		/* toprow = max(toprow, 0)                */
	cmp	r13, r17
	mov	r22, r23
	ble	1f
	mov	r13, r17		/* botrow = min(botrow, vh - 1)           */
1:	shr	1, r16			/* nfirst                                 */
	shr	1, r17			/* nlast                                  */
	mov	r17, r18
	shl	9, r18
	or	r18, r25
	mov	r16, r18
	shl	2, r18
	or	r18, r25
	ori	1, r25, r25		/* stamp                                  */
	mov	r17, r26
	sub	r16, r26
	add	1, r26			/* nwords = nlast - nfirst + 1            */
	add	r17, r23		/* col0 + nlast                           */
	movhi	0x8004, r0, r18
	movea	-1, r18, r18		/* 0x8003FFFF: page bit + word address    */
	and	r18, r23
	movhi	0x0FFC, r0, r18		/* increment -1 in KRAMWA's field         */
	or	r18, r23		/* cursor word for pair nlast             */
	/* the row table: s_walltab->ptr[h8] for h8 <= 255, else none */
	mov	r14, r15
	shr	8, r15
	mov	0, r27
	bne	1f			/* h8 > 255                               */
	shl	2, r14
	add	r19, r14
	ld.w	0[r14], r27		/* tab, or 0 if not built yet             */
1:	movea	2, r27, r27		/* not built yet                          */

	/* ---- per column ---------------------------------------------------- */
.Lcol:
	ld.w	0[r20], r11		/* record source                          */
	ld.w	4[r20], r6		/* record stamp (ClearOld's oldstamp)     */
	cmp	r24, r11
	mov	r22, r7
	bne	.Lchg
	cmp	r25, r6
	mov	r25, r8
	bne	.Lchg
.Lnext:
	add	-1, r30
	movea	8, r20, r20
	movea	1, r21, r21
	movea	256, r22, r22
	movea	256, r23, r23
	bgt	.Lcol

	/* ---- next post ----------------------------------------------------- */
	ld.w	F_END[r29], r10
	movea	POST_SIZE, r28, r28
	cmp	r10, r28
	nop
	bne	.Lpost
.Ldone:
	ld.w	16[sp], r20
	ld.w	20[sp], r21
	ld.w	24[sp], r22
	ld.w	28[sp], r23
	ld.w	32[sp], r24
	ld.w	36[sp], r25
	ld.w	40[sp], r26
	ld.w	44[sp], r27
	ld.w	48[sp], r28
	ld.w	52[sp], r29
	ld.w	56[sp], lp
	addi	60, sp, sp
	jmp	[r31]

	/* The record differs. A column carrying a sprite (dirty bit) over the
	 * same wall post -- same source, same height and valid bit -- whose
	 * sprite composition is unchanged (keep[] set) already holds the right
	 * pixels: leave it, and its record. Anything else is redrawn. */
.Lchg:
	andi	2, r6, r10
	mov	r22, r7
	be	.Lredraw
	ld.b	0[r21], r10		/* keep[column]                           */
	mov	r6, r12
	xor	r25, r12
	mov	r12, r13
	shr	16, r13
	andi	1, r12, r12
	or	r13, r12		/* (old ^ new) & 0xFFFF0001               */
	sub	r24, r11
	or	r11, r12		/* | (source != src)                      */
	cmp	0, r10
	mov	r22, r7
	be	.Lredraw		/* keep[] clear                           */
	cmp	0, r12
	mov	r25, r8
	be	.Lnext			/* kept                                   */
.Lredraw:
	st.w	r24, 0[r20]		/* record = { src, stamp }                */
	st.w	r25, 4[r20]
	st.b	r0, 0[r21]		/* keep[column] = 0: sprite redrawn later */
	mov	r22, r7			/* col0                                   */
	mov	r25, r8			/* new stamp                              */
	jal	_ScalePost_ClearOld	/* r6 = old stamp                         */
	cmp	1, r27
	mov	13, r10
	be	.Lnext			/* empty post: nothing to draw            */
	andi	2, r27, r12		/* bit 1: not built yet                   */
	out.h	r10, 0x600[r0]		/* KRAMWA                                 */
	mov	14, r11
	out.w	r23, 0x604[r0]		/* pair nlast, increment -1               */
	mov	r27, r6			/* (Blast's buffer; unused when building) */
	out.h	r11, 0x600[r0]		/* KRAMWD                                 */
	bne	.Lbuild			/* (flags from the andi)                  */
	mov	r26, r7
	jal	_ScalePost_Blast
	br	.Lnext

	/* First redrawn column of the post: build it from its row table, or
	 * with ScalePost_BuildSlow when it has none yet; then replay. */
.Lbuild:
	addi	-2, r27, r6		/* tab                                    */
	mov	r26, r7
	be	.Lslow
	mov	r24, r8
	mov	r1, r9			/* destination (s_postbuf or 0)           */
	jal	_ScalePost_BuildTab
	mov	r1, r27			/* replay from here on                    */
	br	.Lnext

	/* ScalePost_BuildSlow(h8, nwords, src, dst, vh, cy): C, so r1 and r30
	 * go to the frame around it. h8 = stamp >> 19 (height >= 8 here). */
.Lslow:
	mov	r25, r6
	shr	19, r6			/* h8                                     */
	mov	r24, r8
	mov	r1, r9
	ld.w	F_VHM1[r29], r10
	ld.w	F_CY[r29], r11
	add	1, r10			/* vh                                     */
	st.w	r10, 0[sp]
	st.w	r11, 4[sp]
	st.w	r30, 8[sp]
	st.w	r1, 12[sp]
	jal	_ScalePost_BuildSlow
	ld.w	8[sp], r30
	ld.w	12[sp], r1
	mov	r1, r27
	br	.Lnext

	/* Empty post (h8 < 1): nfirst 0x7f, nlast 0; columns are cleared and
	 * stamped, nothing is drawn. */
.Lempty:
	movea	0x1FD, r25, r25		/* | 0 << 9 | 0x7f << 2 | 1               */
	mov	1, r27
	br	.Lcol
	.size	_DrawPosts_Loop, .-_DrawPosts_Loop
