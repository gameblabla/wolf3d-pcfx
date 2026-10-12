/* wolf_poll.S -- pcfx_present_poll (platform/wolf_video.c), the half of it
 * that runs on every call, in V810 assembly. 2026-10 (c11).
 *
 * The renderer calls the poll on every eighth column, in the ray cast and in
 * the wall drawer: about sixty calls a frame. Nearly all of them read the
 * raster, find this field's RAINBOW arm done or not yet due, find the raster
 * in the picture, and return. As C (pcfx_present_poll plus the
 * rainbow_poll_rearm it called) that path was 21 cache lines in two places
 * in .text, with a stack frame, and pcfxemu showed it missing on nearly
 * every line of every call, evicting as many lines of the renderer's code
 * each time. Here it is 14 lines, a leaf, placed in the hot code layout
 * (section .wolf_hot.PresentPoll, see platform/pcfx_hot.ld).
 *
 * Exactly the C it replaces (pcfx_present_poll_body, kept in wolf_video.c,
 * which still uses it inline in pcfx_present_flush; the C pcfx_present_poll
 * builds with -DWOLF_PRESENTPOLL_C):
 *   if (!(g_pcfx_present_pend | g_pcfx_rainbow_pend)
 *       && s_vce_pal_hi < s_vce_pal_lo)                    return;
 *   r = pcfx_tetsu_raster_stable();   (read, then up to 8 more reads until
 *                                      two in a row agree; else the last)
 *   if (g_pcfx_rainbow_pend)          (rainbow_poll_rearm(r):)
 *       if (r < s_rb_last_raster) s_rb_armed_field = 0;
 *       s_rb_last_raster = r;
 *       if (!s_rb_armed_field && 248 <= r <= 261)
 *           -> pcfx_present_poll_arm(r)  (rainbow_rearm(); armed = 1; then
 *                                         the vblank test and half below)
 *   if (!pcfx_raster_in_vblank(r))    return;      (vblank: r >= 262 || r < 22)
 *   -> pcfx_present_poll_vblank()       (the flip, palette and VDC uploads)
 * The two C functions are reached by a tail jump, so they return straight to
 * the caller.
 *
 * void pcfx_present_poll(void)
 * void pcfx_present_poll_col(void)  -- the same, for callers that have already
 *     found g_pcfx_present_pend | g_pcfx_rainbow_pend nonzero (the renderer's
 *     column polls), so the first test is known to pass.
 * C ABI; uses r6 and r10..r17 only.
 */
#ifndef WOLF_PRESENTPOLL_C

	.set	RB_FIRST,  248		/* RAINBOW_RESTART_RASTER                  */
	.set	RB_SPAN,   13		/* RAINBOW_REARM_LAST_RASTER - RB_FIRST    */
	.set	EVB,       22		/* PCFX_VBLANK_EVB                         */
	.set	ACTIVE,    240		/* PCFX_VBLANK_SVB - PCFX_VBLANK_EVB       */

	.section .wolf_hot.PresentPoll, "ax"
	.align	2
	.global	_pcfx_present_poll
	.global	_pcfx_present_poll_col
_pcfx_present_poll:
	movhi	hi(_g_pcfx_present_pend), r0, r10
	ld.w	lo(_g_pcfx_present_pend)[r10], r10
	movhi	hi(_g_pcfx_rainbow_pend), r0, r11
	ld.w	lo(_g_pcfx_rainbow_pend)[r11], r11
	movhi	hi(_s_vce_pal_hi), r0, r12
	or	r11, r10
	movhi	hi(_s_vce_pal_lo), r0, r13
	bne	_pcfx_present_poll_col
	ld.w	lo(_s_vce_pal_hi)[r12], r12
	ld.w	lo(_s_vce_pal_lo)[r13], r13
	cmp	r13, r12
	nop
	blt	.Lret			/* nothing pending, no palette staged      */

_pcfx_present_poll_col:
	/* r12 = pcfx_tetsu_raster_stable() */
	in.h	0x300[r0], r12
	shr	5, r12
	andi	0x1ff, r12, r12		/* a                                       */
	mov	8, r13			/* tries                                   */
1:	in.h	0x300[r0], r14
	shr	5, r14
	andi	0x1ff, r14, r14		/* b                                       */
	cmp	r12, r14
	movhi	hi(_g_pcfx_rainbow_pend), r0, r10
	be	2f			/* two reads agree: a                      */
	add	-1, r13
	mov	r14, r12		/* a = b                                   */
	bne	1b
2:
	/* rainbow_poll_rearm(r) when g_pcfx_rainbow_pend */
	ld.w	lo(_g_pcfx_rainbow_pend)[r10], r10
	movhi	hi(_s_rb_last_raster), r0, r11
	ld.w	lo(_s_rb_last_raster)[r11], r13
	movhi	hi(_s_rb_armed_field), r0, r14
	cmp	0, r10
	movea	-EVB, r12, r16		/* r - 22, for the vblank test             */
	be	.Lvbl
	st.w	r12, lo(_s_rb_last_raster)[r11]	/* s_rb_last_raster = r         */
	ld.w	lo(_s_rb_armed_field)[r14], r15
	cmp	r13, r12
	movea	-RB_FIRST, r12, r17	/* r - 248                                 */
	bnl	3f			/* r >= previous: same field               */
	mov	0, r15
	st.w	r0, lo(_s_rb_armed_field)[r14]	/* wrapped: a new field began   */
3:	cmp	0, r15
	mov	r12, r6
	bne	.Lvbl			/* armed this field already                */
	cmp	RB_SPAN, r17
	nop
	bh	.Lvbl			/* outside 248..261                        */
	jr	_pcfx_present_poll_arm	/* arm due: rainbow_rearm() and the rest   */
.Lvbl:
	movea	ACTIVE - 1, r0, r17
	cmp	r17, r16
	nop
	bh	1f			/* r >= 262 or r < 22: vertical blanking   */
.Lret:
	jmp	[r31]
1:	jr	_pcfx_present_poll_vblank
	.size	_pcfx_present_poll, .-_pcfx_present_poll

#endif /* !WOLF_PRESENTPOLL_C */
