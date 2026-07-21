/* wolf_fixedmul.S -- hand-scheduled V810 replacement for src/wl_utils.c's
 * FixedMul, called every column of every frame from WallRefresh's ray-cast
 * setup (src/wl_draw.c: `yintercept = FixedMul(ystep,xpartial) + viewy;` /
 * `xintercept = FixedMul(xstep,ypartial) + viewx;`).
 *
 * The C implementation is:
 *   fixed FixedMul(fixed a, fixed b)
 *   { return (fixed)(((int64_t)a * b + 0x8000) >> FRACBITS); }
 *
 * v810-gcc 4.9.4 does NOT recognize "widen both operands to int64_t, then
 * multiply" as a 32x32->64 widening-multiply idiom mappable to V810's
 * native MUL instruction -- confirmed by compiling the equivalent
 * `long long f(int a,int b) { return (long long)a * b; }` in isolation and
 * inspecting the output: it sign-extends both operands to 64 bits in
 * registers and calls libgcc's generic ___multi3 (as this ABI's mul, r30/
 * high halves included, spanning several instructions AND a jal/jmp[lp]
 * pair) -- BENCH=1 profiling confirms this: v810-addr2line maps one of the
 * profile's hot 32-byte buckets to ___multi3's body (~1.5% of a field's
 * cycle budget, entirely attributable to this one call site pattern, on
 * top of the jal/jmp overhead the goal's "avoid call overhead" already
 * targets elsewhere in this pass). A plain `a * b` (32x32->32, no int64_t
 * widening) DOES compile to a single native `mul` instruction (confirmed
 * the same way) -- gcc just doesn't extend that recognition to the
 * widen-then-multiply-then-narrow pattern FixedMul actually needs.
 *
 * V810's MUL reg1, reg2 computes reg2 <- (reg1 * reg2) mod 2^32 (the low
 * 32 bits of the signed 64-bit product) and always additionally leaves the
 * high 32 bits in r30 (architectural side effect, not a second operand).
 * This routine uses that directly: one `mul`, one add (+0x8000, with a
 * carry check into the high half since the rounding add can carry out of
 * the low 32 bits), then reassembles bits [16:47] of the 64-bit rounded
 * product (shift the low half right 16, the high half left 16, OR them
 * together) -- exactly what `(int64_t)a*b + 0x8000) >> 16` truncated to
 * 32 bits computes, with no call, no jal/jmp, no 64-bit software emulation.
 *
 * C signature:  fixed FixedMul(fixed a, fixed b);  (fixed == int32_t)
 * v810-gcc ABI: args in r6 (a), r7 (b); return in r10. Leaf function, no
 * frame. r6-r15 (and r30, MUL's own side-effect register) are caller-saved
 * on this ABI (see lz4_depack.S), so nothing here needs to be preserved.
 */
	.text
	.align 2
	.global	_FixedMul

_FixedMul:
	/* r6 = a, r7 = b */
	mul	r7, r6			/* r6 = lo32(a*b) signed; r30 = hi32(a*b) */
	mov	r30, r9			/* r9 = hi32(a*b)                          */

	/* Rounding bias is +0x8000 (positive 32768) -- NOT representable as a
	 * 16-bit ADDI immediate (0x8000 sign-extends to -32768). Build it as
	 * 0x00010000 - 0x8000 instead (both steps ARE representable: movhi's
	 * upper-16 field takes 1 directly, and -0x8000 is exactly the most
	 * negative 16-bit signed immediate). */
	movhi	1, r0, r8		/* r8 = 0x00010000                          */
	addi	-0x8000, r8, r8		/* r8 = 0x00008000                          */

	add	r8, r6			/* r6 = lo32 + 0x8000; sets CY on unsigned  */
					/* overflow out of the low 32 bits          */
	bnc	.Lfm_nocarry		/* no carry out of the low half: done       */
	add	1, r9			/* propagate the carry into the high half   */
.Lfm_nocarry:

	shr	16, r6			/* r6 = rounded_lo >>> 16 (logical)         */
	shl	16, r9			/* r9 = rounded_hi << 16                    */
	or	r9, r6			/* r6 = bits [16:47] of the rounded product */
	mov	r6, r10			/* return value                             */
	jmp	[r31]
