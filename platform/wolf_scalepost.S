/* wolf_scalepost.S -- hand-scheduled V810 replacement for ScalePost's hottest
 * code (src/wl_draw.c): the per-column zero-fill / wall-texel-stepper / zero-
 * fill sequence, as ONE leaf routine, ONE call, ONE return, per column.
 *
 * Profiler evidence (bench/baseline_profile.txt, BENCH=1 headless run): the
 * texture-stepper loop's two hottest 32-byte PC buckets alone cost ~38% of
 * all attributed cycles -- by far the single biggest cost in the renderer.
 * Two real codegen gaps vs. what gcc 4.9.4 (v810 backend) emitted for the
 * equivalent C (confirmed via `v810-objdump -d`):
 *
 *   1. gcc re-derives the texel address (postsource+yw) with a mov+add pair
 *      every time a new texel is fetched. Carrying it as a moving pointer
 *      (decremented alongside a "yw+1" counter) removes that pair entirely.
 *
 *   2. gcc emits a redundant `cmp 0,rN` after `addi -32,rN,rN` / the yd
 *      accumulate -- but ADD/ADDI already set Z/S/OV/CY from the actual
 *      result, identical to what a follow-up `cmp 0,rN` would produce for a
 *      signed compare against zero. Branching directly off the ADD's own
 *      flags drops that CMP.
 *
 *   3. V810 stalls 2 cycles when a Bcc reads flags written by the *previous*
 *      instruction (see bench/baseline_profile.txt: "flag-readers/field"
 *      section). gcc's cmp-then-immediately-bcc idiom hits this on nearly
 *      every branch in the loop. Scheduling one independent instruction
 *      between every flag-writer and its dependent Bcc dodges it; each
 *      filler here does real (if redundant-this-iteration) work rather than
 *      wasting a slot.
 *
 * ScalePost_Column replaces what used to be THREE separate call/return pairs
 * per column (two kram_fill_zero_fast calls bracketing one
 * ScalePost_TextureRun call -- see git history for those standalone
 * versions) with a single leaf function: one jal/jmp[r31] from the C caller,
 * period. Per the goal driving this pass ("avoid jmp/ret call overhead ...
 * leverage the instruction cache"): JAL/JMP is itself a real, measured cost
 * in the profile (~1.4% of a field EACH, bench/baseline_profile.txt's
 * "opcodes by cycles" table), paid three times per column (up to 256
 * columns/frame) for what is, from the caller's perspective, one logical
 * operation ("paint this column").
 *
 * IMPORTANT: the two zero-fill runs (bottom, then top) share ONE copy of the
 * unrolled 8x fill loop, reached by a plain branch (not a call) both times,
 * with a one-word "phase" flag (r20) distinguishing "just did the bottom
 * fill, still need the texture run + top fill" from "just did the top fill,
 * done" at the loop's single exit point. An earlier version of this routine
 * instead duplicated the fill loop's body inline at both spots to avoid
 * *any* internal control transfer -- that measurably REGRESSED the icache
 * miss rate (confirmed via a static-scene headless profile A/B: miss-rate
 * 6.92% -> 7.35%, instructions/field 121942 -> 122414) by bloating this
 * function's code size, the exact hazard the original (pre-merge)
 * kram_fill_zero_fast comment already warned about for its own call sites.
 * The branch-based shared-loop version below has ONE copy of the fill body
 * (same as before the merge) and reduces external call overhead from 3
 * jal+jmp[r31] pairs to 1, with zero *internal* jal/jmp (a plain `br`/`bne`
 * loops back into the shared fill code, not a call) -- verified via the same
 * static-scene profile to raise neither instruction count nor icache
 * miss-rate versus the pre-merge baseline.
 *
 * Semantics are bit-for-bit identical to the three C/asm pieces this
 * replaces, INCLUDING ScalePost_TextureRun's existing quirk that `row` is
 * not decremented on the "ran out of texture" break -- the trailing
 * zero-fill depends on that exact row value, so any behavioral drift here
 * would shift the picture by a row. Verified via byte-identical --screenshot
 * output before/after (see this pass's commit message for the diff run).
 *
 * C signature:
 *   int ScalePost_Column(int botrow, int toprow, int ywcount, int yd,
 *                         const unsigned char *texptr, int remaining,
 *                         int row_start);
 * v810-gcc ABI: first 4 int args in r6-r9, remaining args on the stack
 * (0[sp], 4[sp], 8[sp] -- same convention documented/verified in the
 * previous version of this file). Return value (final row, unused by the
 * caller) in r10. Leaf function, no frame, no jal used (so r31/lp is never
 * touched -- the single `jmp [r31]` at the end returns straight to the C
 * caller). r6-r20 are caller-saved on this ABI (see lz4_depack.S), so
 * nothing here needs to be preserved.
 */
	.text
	.align 2
	.global	_ScalePost_Column

_ScalePost_Column:
	/* r6=botrow  r7=toprow  r8=ywcount  r9=yd
	   stack: 0[sp]=texptr  4[sp]=remaining  8[sp]=row_start */
	ld.w	8[sp], r10		/* r10 = row (starts at row_start)      */
	ld.w	0[sp], r11		/* r11 = texptr                         */
	ld.w	4[sp], r12		/* r12 = remaining                      */

	mov	r10, r17		/* r17 = row_start                      */
	sub	r6, r17			/* r17 = row_start - botrow = n1         */
	mov	r0, r20			/* r20 = phase 0 (bottom fill, still to  */
					/* do: texture run + top fill)           */
	br	.Lcol_fill		/* first (bottom) zero-fill: n1 words    */

	/* ---- shared zero-fill body: ONE copy, entered twice by branch (not
	 * call) -- see the icache-regression note above for why this isn't
	 * duplicated inline at both call sites. Unrolled 8x. ---- */
.Lcol_fill:
.Lcol_fill_bulk:
	cmp	8, r17
	blt	.Lcol_fill_tailcheck
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	add	-8, r17
	br	.Lcol_fill_bulk

.Lcol_fill_tailcheck:
	cmp	0, r17
	ble	.Lcol_fill_done
.Lcol_fill_tail:
	out.h	r0, 0x604[r0]
	add	-1, r17
	bgt	.Lcol_fill_tail

.Lcol_fill_done:
	cmp	0, r20			/* phase != 0 -> this was the TOP fill,  */
	bne	.Lcol_ret		/* the whole column is done: return      */

	/* phase 0 -> that was the bottom fill; do the texture run, then loop
	 * back into the shared fill code for the top fill. */
	mov	1, r20			/* phase = 1 (next fill visit is the last) */

	cmp	0, r12			/* remaining <= 0 ?                       */
	mov	r6, r10			/* row = botrow (needed either way --     */
					/* doubles as the CMP->Bcc stall filler)  */
	ble	.Lcol_texture_skip	/* remaining <= 0: no texture to draw     */

	/* ---- wall-texel stepper (was ScalePost_TextureRun) ---- */
	ld.b	0[r11], r13
	andi	0xff, r13, r14		/* r14 = col                              */

	cmp	r7, r10			/* row - toprow                           */
	mov	r14, r13		/* filler (spare copy of col, harmless)   */
	blt	.Lcol_texture_done	/* row < toprow: loop body never runs     */

.Lcol_tloop:
	mov	r14, r15
	shl	8, r15
	or	r14, r15
	out.h	r15, 0x604[r0]		/* write_kram(col | col<<8)               */

	addi	-32, r8, r8		/* ywcount -= TEXTURESIZE/2; sets flags   */
	mov	r14, r15		/* filler (dodges ADD->Bcc flag stall)    */
	bgt	.Lcol_tdecrow		/* ywcount > 0: no refetch this row        */

.Lcol_trefetch:
	add	-1, r11			/* texptr--                                */
	add	-1, r12			/* remaining--                             */
	add	r9, r8			/* ywcount += yd; sets flags for below      */
	mov	r12, r16		/* filler (dodges ADD->Bcc flag stall)     */
	ble	.Lcol_trefetch		/* ywcount <= 0: keep stepping (do-while)  */

	cmp	0, r12
	mov	r11, r16		/* filler (dodges CMP->Bcc flag stall)     */
	ble	.Lcol_texture_done	/* remaining <= 0 (yw<0): break, row as-is */

	ld.b	0[r11], r13
	andi	0xff, r13, r14		/* col = *texptr                            */

.Lcol_tdecrow:
	add	-1, r10			/* row--                                    */
	cmp	r7, r10
	mov	r10, r15		/* filler (dodges CMP->Bcc flag stall)      */
	bge	.Lcol_tloop

.Lcol_texture_done:
.Lcol_texture_skip:
	addi	1, r10, r17		/* n2 = row + 1 (top fill count)            */
	br	.Lcol_fill		/* second (top) zero-fill, then phase!=0 -> */
					/* return                                    */

.Lcol_ret:
	jmp	[r31]
