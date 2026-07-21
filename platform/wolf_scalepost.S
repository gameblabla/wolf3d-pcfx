/* wolf_scalepost.S -- hand-scheduled V810 replacement for ScalePost's hottest
 * loop (src/wl_draw.c): the per-row wall-texel fetch/pack/store stepper.
 *
 * Profiler evidence (bench/baseline_profile.txt, BENCH=1 headless run):
 * this loop's two hottest 32-byte PC buckets alone (0x01a6c0, 0x01a6e0) cost
 * 589M of the run's 1556M attributed cycles (~38%) -- by far the single
 * biggest cost in the renderer, well past the OUT_H/KRAM-write share (15.7%
 * of all cycles) that earlier commits (1173732, c161888) already fixed.
 * Two real codegen gaps vs. what gcc 4.9.4 (v810 backend) emitted for the
 * equivalent C (confirmed via `v810-objdump -d` on the previous build):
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
 *      instruction (see bench/baseline_profile.txt: "flag-readers/field:
 *      stalled=99.8%", 14.66% of a whole field's cycle budget). gcc's
 *      cmp-then-immediately-bcc idiom hits this on nearly every branch in
 *      the loop. Scheduling one independent instruction between every
 *      flag-writer and its dependent Bcc dodges it; each filler here does
 *      real (if redundant-this-iteration) work rather than wasting a slot.
 *
 * Semantics are bit-for-bit identical to the C loop it replaces, INCLUDING
 * its existing quirk that `row` is not decremented on the "ran out of
 * texture" break (see the caller in wl_draw.c) -- the bottom zero-fill loop
 * relies on that exact row value, so any behavioral drift here would shift
 * the picture by a row. Verified via byte-identical --screenshot output
 * before/after (see bench/ optimization commit message for the diff run).
 *
 * C signature:
 *   int ScalePost_TextureRun(int row, int toprow, int ywcount, int yd,
 *                            const unsigned char *texptr, int remaining);
 * v810-gcc ABI: first 4 int args in r6-r9, remaining args on the stack
 * (0[sp], 4[sp] -- confirmed by compiling a 6-arg probe function and
 * inspecting its prologue), return value in r10. Leaf function, no frame.
 * r6-r15 are caller-saved on this ABI (see lz4_depack.S), so nothing here
 * needs to be preserved.
 */
	.text
	.align 2
	.global	_ScalePost_TextureRun

_ScalePost_TextureRun:
	/* r6=row  r7=toprow  r8=ywcount  r9=yd */
	ld.w	0[sp], r10		/* r10 = texptr (postsource + yw)      */
	ld.w	4[sp], r11		/* r11 = remaining (== yw + 1)          */
	ld.b	0[r10], r12
	andi	0xff, r12, r13		/* r13 = col                            */

	cmp	r7, r6			/* row - toprow                         */
	mov	r13, r12		/* filler (spare copy of col, harmless) */
	blt	.Lsp_done		/* row < toprow: loop body never runs   */

.Lsp_loop:
	mov	r13, r14
	shl	8, r14
	or	r13, r14
	out.h	r14, 0x604[r0]		/* write_kram(col | col<<8)             */

	addi	-32, r8, r8		/* ywcount -= TEXTURESIZE/2; sets flags */
	mov	r13, r14		/* filler (dodges ADD->Bcc flag stall)  */
	bgt	.Lsp_decrow		/* ywcount > 0: no refetch this row      */

.Lsp_refetch:
	add	-1, r10			/* texptr--                              */
	add	-1, r11			/* remaining--                           */
	add	r9, r8			/* ywcount += yd; sets flags for below   */
	mov	r11, r15		/* filler (dodges ADD->Bcc flag stall)   */
	ble	.Lsp_refetch		/* ywcount <= 0: keep stepping (do-while) */

	cmp	0, r11
	mov	r10, r15		/* filler (dodges CMP->Bcc flag stall)   */
	ble	.Lsp_done		/* remaining <= 0 (yw<0): break, row unchanged */

	ld.b	0[r10], r12
	andi	0xff, r12, r13		/* col = *texptr                         */

.Lsp_decrow:
	add	-1, r6			/* row--                                 */
	cmp	r7, r6
	mov	r6, r14			/* filler (dodges CMP->Bcc flag stall)   */
	bge	.Lsp_loop

.Lsp_done:
	mov	r6, r10
	jmp	[r31]

/* void kram_fill_zero_fast(int n) -- zero-fill `n` KRAM words at the
 * already-set cursor (see platform/pcfx.h). Unrolled 8x: one loop-control
 * compare+branch per 8 writes instead of gcc's one cmp+bne per pixel (the
 * ScalePost zero-fill runs this replaces averaged tens of pixels per call --
 * see bench/baseline_profile.txt's OUT_H/BE/BNE cycle shares). Kept as a
 * real out-of-line function (not inlined at both of ScalePost's call
 * sites) so the unrolled body exists once, not twice -- an earlier inlined
 * version measurably hurt icache miss-rate by bloating ScalePost itself.
 * n<=0 is a safe no-op. */
	.global	_kram_fill_zero_fast

_kram_fill_zero_fast:
	/* r6 = n */
.Lfz_bulk:
	cmp	8, r6
	blt	.Lfz_tailcheck
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	out.h	r0, 0x604[r0]
	add	-8, r6
	br	.Lfz_bulk

.Lfz_tailcheck:
	cmp	0, r6
	ble	.Lfz_done
.Lfz_tail:
	out.h	r0, 0x604[r0]
	add	-1, r6
	bgt	.Lfz_tail

.Lfz_done:
	jmp	[r31]
