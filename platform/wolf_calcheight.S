/* wolf_calcheight.S -- hand-scheduled V810 replacement for src/wl_draw.c's
 * CalcHeight(), called once per wall post (up to 256/frame). Until c8 from
 * the ray cast's Start*Post / Hit*Door handlers; since c9 from OpenPosts, on
 * intercepts the ray cast recorded (CalcHeightXY entry, see below).
 *
 * The C implementation is:
 *   int16_t CalcHeight(void)
 *   {
 *       fixed gx = xintercept - viewx;
 *       fixed gy = yintercept - viewy;
 *       fixed gxt = FixedMul(gx, viewcos);
 *       fixed gyt = FixedMul(gy, viewsin);
 *       fixed nx = gxt - gyt;
 *       if (nx < MINDIST) nx = MINDIST;
 *       return (int16_t)(heightnumerator / (nx >> 8));
 *   }
 *
 * v810-objdump on the pre-this-change build confirmed gcc compiles this as
 * a NON-leaf function: it spills r28/r29/lp to a 3-word stack frame solely
 * to survive two `jal _FixedMul` calls, then reloads/returns. Per this
 * pass's directive (avoid jal/jmp call overhead, don't trust the compiler,
 * leverage the icache), this rewrites CalcHeight as a true leaf: both
 * FixedMul calls are inlined directly (same MUL + rounding-carry + reassemble
 * sequence as platform/wolf_fixedmul.S -- see that file's comment for why
 * v810-gcc can't derive this from the C source itself), so there is no jal
 * out of this function at all, and therefore no need to save/restore
 * lp/r28/r29 either -- the whole prologue/epilogue this pass's profiler
 * caught gcc paying on every single column disappears along with the two
 * FixedMul call/return round trips.
 *
 * The nx<MINDIST clamp keeps gcc's own optimization of constant-folding
 * MINDIST>>8 (0x5800>>8 = 88) instead of computing a runtime shift of a
 * clamped-to-constant value -- confirmed identical to the compiler's own
 * codegen for this branch via the same objdump comparison.
 *
 * Return value truncation: verified via the same objdump that gcc's own
 * CalcHeight does NOT mask/sign-extend the div result to 16 bits before
 * returning in r10 -- the (int16_t) cast is left to the caller's 16-bit
 * store (`wallheight[pixx] = CalcHeight();`, wallheight is int16_t[]), so
 * this routine matches that behavior exactly (no extra truncation here).
 *
 * C signatures: int16_t CalcHeight(void) (intercepts from g_cast) and
 * int16_t CalcHeightXY(fixed xi, fixed yi) (r6, r7); return in r10.
 * v810-gcc ABI: r6-r15 (and r30, MUL/DIV's side-effect register) are
 * caller-saved (see wolf_fixedmul.S) -- this leaf function uses only those,
 * so nothing needs to be preserved.
 */
	/* c9: called (through CalcHeightXY below) only from OpenPosts, the pass
	 * after the ray cast -- see src/wl_draw.c's DEFERRED POST HEIGHTS. Its
	 * own section, placed by platform/pcfx_hot.ld's HOT CODE LAYOUT. */
#include "wl_cast_offs.h"

	.section .wolf_hot.CalcHeight, "ax"
	.align 2
	.global	_CalcHeight
	.global	_CalcHeightXY

_CalcHeight:
	/* xintercept/yintercept now live in src/wl_draw.c's single g_cast block
	 * (see its comment): one base materialization serves both, and the two
	 * offsets come from src/wl_cast_offs.h, which wl_draw.c static-asserts
	 * against the struct's real layout. */
	movhi	hi(_g_cast), r0, r13
	movea	lo(_g_cast), r13, r13
	ld.w	WOLF_CAST_OFF_XINTERCEPT[r13], r6
	ld.w	WOLF_CAST_OFF_YINTERCEPT[r13], r7
	/* falls through */

/* int16_t CalcHeightXY(fixed xintercept, fixed yintercept)  (c9)
 * The same function with the intercepts as arguments (r6, r7) instead of read
 * from g_cast: OpenPosts (src/wl_draw.c) now works out every post's height
 * from intercepts the trace loop recorded, so this routine no longer runs
 * inside the trace loop at all -- see the DEFERRED POST HEIGHTS comment
 * there. Everything below is unchanged. */
_CalcHeightXY:
	/* r6 = gx = xintercept - viewx */
	movhi	hi(_viewx), r0, r10
	ld.w	lo(_viewx)[r10], r9
	sub	r9, r6

	/* r8 = gy = yintercept - viewy */
	mov	r7, r8
	movhi	hi(_viewy), r0, r10
	ld.w	lo(_viewy)[r10], r9
	sub	r9, r8

	/* r6 = gxt = FixedMul(gx, viewcos), inlined (no jal) */
	movhi	hi(_viewcos), r0, r10
	ld.w	lo(_viewcos)[r10], r7
	mul	r7, r6			/* r6 = lo32(gx*viewcos); r30 = hi32 */
	mov	r30, r11
	movhi	1, r0, r12
	addi	-0x8000, r12, r12	/* r12 = 0x8000 (see wolf_fixedmul.S) */
	add	r12, r6			/* rounding add; sets CY on carry out  */
	bnc	.Lch_nc1
	add	1, r11
.Lch_nc1:
	shr	16, r6
	shl	16, r11
	or	r11, r6			/* r6 = gxt */

	/* r8 = gyt = FixedMul(gy, viewsin), inlined (no jal) */
	movhi	hi(_viewsin), r0, r10
	ld.w	lo(_viewsin)[r10], r9
	mul	r9, r8			/* r8 = lo32(gy*viewsin); r30 = hi32 */
	mov	r30, r11
	movhi	1, r0, r12
	addi	-0x8000, r12, r12
	add	r12, r8
	bnc	.Lch_nc2
	add	1, r11
.Lch_nc2:
	shr	16, r8
	shl	16, r11
	or	r11, r8			/* r8 = gyt */

	sub	r8, r6			/* r6 = nx = gxt - gyt */

	/* nx < MINDIST (0x5800) ? use the constant-folded MINDIST>>8 (88)
	 * without a runtime shift, else nx >> 8 (arithmetic, matches gcc). */
	movea	22527, r0, r11		/* MINDIST - 1 */
	cmp	r11, r6
	bgt	.Lch_noclamp		/* nx > MINDIST-1, i.e. nx >= MINDIST */
	movea	88, r0, r11
	br	.Lch_div
.Lch_noclamp:
	mov	r6, r11
	sar	8, r11
.Lch_div:
	movhi	hi(_heightnumerator), r0, r10
	ld.w	lo(_heightnumerator)[r10], r10
	div	r11, r10		/* r10 = heightnumerator / r11 */
	jmp	[r31]
	.size	_CalcHeight, .-_CalcHeight
	.size	_CalcHeightXY, .-_CalcHeightXY
