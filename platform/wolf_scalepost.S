/* wolf_scalepost.S -- hand-scheduled V810 replacement for ScalePost's hottest
 * code (src/wl_draw.c): the per-column zero-fill / wall-texel-stepper / zero-
 * fill sequence, as ONE leaf routine, ONE call, ONE return, per column.
 *
 * 2026-07-21, PACKED-PAIR rewrite (the "sideways renderer" second step --
 * see platform/pcfx_kram.h's top comment for the layout/affine derivation):
 * KRAM BGMODE_256 holds TWO 8bpp pixels per 16-bit word, and under the
 * transposed layout the two bytes of a word are two vertically-adjacent
 * rows of the SAME column -- exactly the bytes this routine produces
 * back-to-back. This routine therefore emits ONE out.h per TWO rows
 * (high byte = even row, low byte = odd row), instead of the previous
 * one-fat-pixel-word-per-row: the OUT_H count of the single biggest
 * per-frame cost in the whole program (every row of every column, every
 * frame -- ~19% of a field, bench/README.md) is halved outright. The
 * caller pre-seeks the KRAM cursor to PAIR word (row_start>>1) of the
 * column with auto-increment -1 and the routine walks words downward.
 *
 * The routine is a straight byte-emitter over three phases -- bottom
 * zero-fill (rows row_start..botrow+1), wall texels (rows botrow..R),
 * top zero-fill (rows R-1..0) -- with pairs closed at phase boundaries:
 *   - row_start (= viewheight-1 = 207) is ODD, so the column's first byte
 *     opens a fresh word; total bytes are always viewheight (even), so
 *     exactly viewheight/2 words are written per column, no partial word
 *     ever left dangling.
 *   - a phase boundary at an odd row leaves a "pending" low byte (r18);
 *     the next phase's first byte (even row) completes that word.
 * The texel stepper is unrolled 2x by row parity (.Lt_odd stashes the low
 * byte, .Lt_even packs and writes), so there is no per-row parity test --
 * the parity is the loop structure itself. The zero fills write zero WORDS
 * (0x0000 = two index-0 pixels), so their OUT_H count is halved too.
 *
 * Semantics vs. the pre-packed version: visible-pixel-exact. The one
 * deliberate difference: the old code's texture-exhausted break wrote its
 * trailing fill from the un-decremented row (n2 = row+1), whose final
 * write landed at word offset -1 -- i.e. in the adjacent KRAM row's
 * 208..255 padding tail, sampled by no display pixel (dst_y <= 239 only
 * reaches pair words 0..119). This version emits exactly rows R-1..0 and
 * never underruns word 0; the invisible padding write is not reproduced.
 *
 * Scheduling notes carried over from the previous version (see git
 * history for the measured evidence): branch directly off ADD/ADDI's own
 * flags instead of a redundant CMP where possible, and put one
 * independent filler instruction between each flag-writer and its
 * dependent Bcc to dodge the V810's 2-cycle flag-forwarding stall. The
 * two zero-fill phases share ONE copy of the unrolled 8x fill body
 * (reached by plain branches, phase-flagged in r19) -- duplicating it
 * inline measurably regressed icache miss-rate when tried (6.92% ->
 * 7.35%, see bench/README.md's ScalePost_Column section).
 *
 * 2026-07-22, POST COALESCING (see src/wl_draw.c's `postwidth` comment): as
 * it emits each word the routine now writes it BOTH to KRAM (out.h, ~8.3
 * cycles -- the post's first screen column, exactly as before) AND to a
 * caller-supplied RAM word buffer (st.h, ~3 cycles). ScalePost_Blast() then
 * replays that buffer into each of the post's REMAINING columns. A one-column
 * post therefore pays only the extra st.h and never touches the buffer again,
 * while an N-column post runs this stepper once instead of N times. Restoring the DOS renderer's merging of
 * adjacent columns that share a texture column means a run of N columns now
 * runs this stepper ONCE and pays only N cheap blasts, instead of N full
 * stepper passes; a height-weighted histogram of the movement benchmark put
 * 92% of all wall-drawing work in runs of N=2..5.
 *
 * The buffer is filled in EMISSION order (dst[0] first), and Blast replays it
 * into a cursor opened at the same start word with the same -1 increment, so
 * the KRAM mapping is bit-for-bit what the old direct-write version produced.
 *
 * C signatures:
 *   int  ScalePost_Build(int botrow, int toprow, int ywcount, int yd,
 *                         const unsigned char *texptr, int remaining,
 *                         int row_start, unsigned short *dst);
 *   void ScalePost_Blast(const unsigned short *src, int nwords);
 * ScalePost_Blast accepts any nwords >= 1 (2026-10: span clearing passes
 * the post's own pair count; it used to require a multiple of 8).
 * row_start MUST be odd (it is viewheight-1; viewheight is even).
 * v810-gcc ABI: first 4 int args in r6-r9, remaining args on the stack
 * (0[sp], 4[sp], 8[sp]). Return value (scratch, unused by the caller) in
 * r10. Leaf function, no frame, no jal used (so r31/lp is never touched --
 * the single `jmp [r31]` at the end returns straight to the C caller).
 *
 * REGISTER SAFETY (2026-07-22 -- this was a real, shipped bug): only
 * r6..r19 are caller-saved on v810-gcc. r20..r29 are CALLEE-saved -- verify
 * with `v810-objdump -d` on any build: gcc's prologues spill exactly
 * r20..r29 to the stack frame (r29 in 297 functions, r28 in 219, ... r20 in
 * 39) and never r6..r19 except as ordinary around-call live-range spills.
 * This routine's earlier header claimed "r6-r20 are caller-saved" and used
 * r20 as its fill-phase flag, so every column it drew silently destroyed
 * whatever the CALLER chain held in r20. It is reached from WallRefresh's
 * per-column loop (WallRefresh -> Hit*Wall -> ScalePost -> here), so the
 * casualty was one of the ray-cast's own live variables -- which one, and
 * whether it mattered, depended entirely on register allocation, i.e. it
 * changed with any unrelated edit anywhere in wl_draw.c. Symptom: sliding
 * pushwalls were mostly not drawn, because the corrupted value made
 * WallRefresh's `tilehit == BIT_WALL` handler reject the hit and trace on
 * through the moving wall. The flag now lives in r19, inside the
 * caller-saved range, like every other register this file uses.
 *
 * Register map:
 *   r6=botrow r7=toprow r8=ywcount r9=yd r10=row r11=texptr r12=remaining
 *   r13=ld.b scratch r14=col r15=scratch/filler r16=dst write pointer
 *   r17=fill word count r18=pending low byte r19=fill phase flag (0: texture
 *   section follows, 1: return after fill)
 * r16 used to be a pure flag-stall filler; those fillers are now `mov r16,r16`
 * (equally flag-neutral, clobbers nothing) so r16 can carry the dst pointer --
 * every register this file touches still stays inside the caller-saved r6..r19
 * range (see the REGISTER SAFETY note above).
 */
	/* .wolf_draw_hot: linked contiguously with ScalePost/DrawPosts (their
	 * only callers) into a 1 KB-aligned, <= 1 KB text cluster so the draw
	 * phase cannot conflict with itself in the 1 KB direct-mapped icache --
	 * see src/wl_draw.c's deferred-post-list comment and platform/
	 * pcfx_hot.ld. */
	.section .wolf_draw_hot, "ax"
	.align 2
	.global	_ScalePost_Build
	.global	_ScalePost_Blast

_ScalePost_Build:
	/* r6=botrow  r7=toprow  r8=ywcount  r9=yd
	   stack: 0[sp]=texptr  4[sp]=remaining  8[sp]=row_start */
	ld.w	8[sp], r10		/* r10 = row_start (odd)                 */
	ld.w	0[sp], r11		/* r11 = texptr                          */
	ld.w	4[sp], r12		/* r12 = remaining                       */
	ld.w	12[sp], r16		/* r16 = dst (RAM word buffer)           */

	mov	r10, r17
	sub	r6, r17			/* n1 = row_start - botrow  (bytes)      */
	shr	1, r17			/* full zero WORDS in the bottom fill    */
	add	1, r10
	add	r16, r10		/* r10 = dst + 2*((row_start+1)/2): one past
					   the column's last word. Every exit fills
					   up to it (span clearing, 2026-10). */
	mov	r0, r19			/* phase 0: texture section after fill   */
	br	.Lfill			/* bottom fill; if botrow is EVEN, n1 is
					   odd and the dropped half-word is the
					   pending zero low byte at row botrow+1
					   (r18 is loaded with 0 at .Ltex_entry) */

/* int ScalePost_BuildSpan(int botrow, int toprow, int ywcount, int yd,
 *                         const unsigned char *texptr, int remaining,
 *                         unsigned short *dst)
 * Span-clearing variant (src/wl_draw.c, ScalePost_DrawCached): emits ONLY the
 * pair words the post itself covers, (botrow>>1) - (toprow>>1) + 1 of them,
 * into KRAM (cursor pre-seeked to pair word botrow>>1, increment -1) and the
 * RAM buffer. No bottom or top zero fill: the caller zeroes just the pairs
 * the previous contents of the column covered outside this post. The texel
 * stepper and its edge handling are the shared code below, byte for byte;
 * the texture-exhausted exits zero-fill the rest of the SPAN (up to r10)
 * instead of the rest of the column. Requires botrow >= toprow. */
	.global	_ScalePost_BuildSpan
_ScalePost_BuildSpan:
	ld.w	0[sp], r11		/* r11 = texptr                          */
	ld.w	4[sp], r12		/* r12 = remaining                       */
	ld.w	8[sp], r16		/* r16 = dst (RAM word buffer)           */
	mov	r6, r10
	shr	1, r10			/* botrow>>1                             */
	mov	r7, r17
	shr	1, r17			/* toprow>>1                             */
	sub	r17, r10
	add	1, r10			/* words in the span                     */
	add	r10, r10
	add	r16, r10		/* r10 = dst + 2*words (end pointer)     */
	br	.Ltex_entry

	/* ---- shared zero-WORD fill: ONE copy, entered three times by branch
	 * (not call). r17 = word count, unrolled 8x. ---- */
.Lfill:
.Lfill_bulk:
	cmp	8, r17
	blt	.Lfill_tailcheck
	/* NOTE (measured 2026-07-23): do NOT convert these to the 0xBC000000
	 * direct-write window the way ScalePost_Blast does. Pairing them into
	 * ST.W/OUT.W halves the write count but makes the buffer store and the
	 * KRAM write land in the SAME op class back-to-back, and the V810
	 * charges +1 when a store immediately follows a store (and +1/+3 for
	 * back-to-back OUT.H/OUT.W). Only an IMMEDIATELY preceding op of the
	 * same class counts -- any ordinary ALU op in between resets the
	 * interlock -- so the st.h/out.h alternation below pays nothing, while
	 * a buffer-store + window-store pair pays on every word. Measured:
	 * st.h-to-window static 546->530 / 21.42->20.85 fps; out.w-paired
	 * fill a wash (21.40). Blast wins from the window only because its
	 * ld.w/st.w alternation likewise never puts two stores adjacent. */
	st.h	r0, 0[r16]
	out.h	r0, 0x604[r0]
	st.h	r0, 2[r16]
	out.h	r0, 0x604[r0]
	st.h	r0, 4[r16]
	out.h	r0, 0x604[r0]
	st.h	r0, 6[r16]
	out.h	r0, 0x604[r0]
	st.h	r0, 8[r16]
	out.h	r0, 0x604[r0]
	st.h	r0, 10[r16]
	out.h	r0, 0x604[r0]
	st.h	r0, 12[r16]
	out.h	r0, 0x604[r0]
	st.h	r0, 14[r16]
	out.h	r0, 0x604[r0]
	addi	16, r16, r16		/* NOT `add 16,r16`: V810's ADD imm form
					 * is a 5-bit SIGNED field (-16..+15), so 16
					 * silently assembles as -16. Use the
					 * 16-bit-immediate ADDI form.            */
	add	-8, r17
	br	.Lfill_bulk

.Lfill_tailcheck:
	cmp	0, r17
	ble	.Lfill_done
.Lfill_tail:
	st.h	r0, 0[r16]
	out.h	r0, 0x604[r0]
	add	2, r16
	add	-1, r17
	bgt	.Lfill_tail

.Lfill_done:
	cmp	0, r19			/* phase != 0 -> that was the TOP fill:  */
	bne	.Lret			/* whole column done, return             */

	/* ---- texture-section entry (phase 0 fill just finished) ----
	 * r10 becomes row MINUS toprow, not the raw row. The loop's two
	 * "have we reached the top of the post yet" tests were each a
	 * `add -1,r10 / cmp r7,r10 / filler / Bcc` quartet; biasing the
	 * counter lets the ADD's own flags drive the branch, dropping both
	 * CMPs (2 of 21 instructions per emitted word, in the hottest loop in
	 * the program). The exits convert back with `add r7, r10` -- r7
	 * (toprow) is never modified, and .Lskip_tex biases itself the same
	 * way so both paths reach the shared exits with the same convention. */
.Ltex_entry:
	sub	r7, r6
	add	1, r6			/* r6 = visible wall rows remaining       */
	cmp	0, r12
	ble	.Lzero_fresh
	ld.b	0[r11], r13
	andi	0xff, r13, r14		/* r14 = current texture colour          */

	/* A wall ending on an EVEN bottom row shares its first pair word with
	 * the transparent odd row immediately below it. Emit that one pixel
	 * first; the main loop can then consume two complete wall rows per
	 * iteration with only one top-bound test per pair. */
	add	r7, r6
	add	-1, r6			/* recover botrow for the parity test     */
	andi	1, r6, r15
	add	1, r6
	sub	r7, r6			/* back to wall-row count                 */
	cmp	0, r15
	bne	.Lpair_check
	mov	r14, r15
	shl	8, r15
	st.h	r15, 0[r16]
	out.h	r15, 0x604[r0]
	add	2, r16
	addi	-32, r8, r8
	mov	r16, r16
	bgt	.Lfirst_advanced
.Lfirst_rf:
	add	-1, r11
	add	-1, r12
	add	r9, r8
	mov	r16, r16
	ble	.Lfirst_rf
	cmp	0, r12
	mov	r16, r16
	ble	.Lfirst_exhausted
	ld.b	0[r11], r13
	andi	0xff, r13, r14
.Lfirst_advanced:
	add	-1, r6
	mov	r16, r16
	ble	.Lwall_complete

.Lpair_check:
	cmp	2, r6
	blt	.Lodd_tail
.Lpair_loop:
	mov	r14, r18		/* low byte: current odd display row      */
	addi	-32, r8, r8
	mov	r16, r16
	bgt	.Llow_advanced
.Llow_rf:
	add	-1, r11
	add	-1, r12
	add	r9, r8
	mov	r16, r16
	ble	.Llow_rf
	cmp	0, r12
	mov	r16, r16
	ble	.Llow_exhausted
	ld.b	0[r11], r13
	andi	0xff, r13, r14
.Llow_advanced:
	mov	r14, r15
	shl	8, r15
	or	r18, r15
	st.h	r15, 0[r16]
	out.h	r15, 0x604[r0]
	add	2, r16
	addi	-32, r8, r8
	mov	r16, r16
	bgt	.Lhigh_advanced
.Lhigh_rf:
	add	-1, r11
	add	-1, r12
	add	r9, r8
	mov	r16, r16
	ble	.Lhigh_rf
	cmp	0, r12
	mov	r16, r16
	ble	.Lhigh_exhausted
	ld.b	0[r11], r13
	andi	0xff, r13, r14
.Lhigh_advanced:
	add	-2, r6
	cmp	2, r6
	mov	r16, r16
	bge	.Lpair_loop
	br	.Lodd_tail

.Lodd_tail:
	cmp	0, r6
	ble	.Lwall_complete
	st.h	r14, 0[r16]		/* odd top row; transparent even partner */
	out.h	r14, 0x604[r0]
	add	2, r16

.Lwall_complete:
	mov	r10, r17
	sub	r16, r17		/* bytes left to the end pointer         */
	shr	1, r17			/* = words of top fill (toprow>>1 in the
					   full column, 0 in a span)             */
	mov	1, r19
	br	.Lfill

.Lfirst_exhausted:
	add	-1, r6
	br	.Lzero_fresh
.Lhigh_exhausted:
	add	-2, r6
	br	.Lzero_fresh
.Llow_exhausted:
	st.h	r18, 0[r16]		/* low wall pixel + transparent high byte */
	out.h	r18, 0x604[r0]
	add	2, r16
	add	-1, r6
.Lzero_fresh:
	mov	r10, r17
	sub	r16, r17		/* texture exhausted: zero whatever is   */
	shr	1, r17			/* left up to the end pointer            */
	mov	1, r19
	br	.Lfill

.Lret:
	jmp	[r31]

/* ---------------------------------------------------------------------------
 * void ScalePost_Blast(const unsigned short *src, int nwords)
 *
 * Stream a column built by ScalePost_Build into KRAM through the already-seeked
 * write cursor (caller does FB_at(start, -1)). Reads the buffer 32 bits at a
 * time -- src is 4-byte aligned and the low half is the earlier word, which is
 * the one that must be emitted first -- and is unrolled 4 words deep, so the
 * per-word cost is one out.h plus ~0.4 of an instruction. nwords must be a
 * nonzero multiple of 8 (it is viewheight/2 = 120).
 *
 * Leaf; uses only r6..r9, all caller-saved.
 * ------------------------------------------------------------------------ */
	.align 5			/* 32-byte aligned: keeps this routine out of
				 * ScalePost_Build's last profile bucket, so the
				 * two are attributed separately */
_ScalePost_Blast:
	/* r6 = src, r7 = nwords (nonzero multiple of 8)
	 *
	 * KRAM writes go through the 0xBC000000 DIRECT-WRITE WINDOW, not
	 * `out.h ..., 0x604[r0]`. The PC-FX maps four write-only burst
	 * windows into the upper memory space -- 0xB0=VCE data, 0xB4=VDC-A
	 * data, 0xB8=VDC-B data, 0xBC=KING KRAM_DATA (reg 0x0e) -- so an
	 * ordinary store to any address in 0xBC000000-0xBFFFFFFF pushes one
	 * halfword through the same auto-incrementing KRAM write cursor the
	 * port write uses. The address bits are ignored: it is a mirror of
	 * the data port, not address-mapped KRAM, so the caller still seeks
	 * with FB_at() exactly as before and the KRAM mapping is unchanged.
	 *
	 * Two wins over out.h, both per word:
	 *  - the window sits on the 16-bit bus, so a 32-bit ST.W is split by
	 *    the bus into two halfword writes -- ONE instruction pushes TWO
	 *    KRAM words, and the low half goes first (same order the old
	 *    `out.h` / `shr 16` / `out.h` pair produced).
	 *  - a store does not pay OUT's fixed issue cost, and back-to-back
	 *    stores do not pay the back-to-back-OUT penalty.
	 * Net: 11 instructions per 8 words instead of 19, and the loop drops
	 * from 8 port transactions to 4 stores.
	 */
	movhi	0xBC00, r0, r10		/* r10 = KRAM direct-write window       */
	cmp	8, r7
	blt	.Lblast_tail
.Lblast:
	ld.w	0[r6], r8
	st.w	r8, 0[r10]
	ld.w	4[r6], r9
	st.w	r9, 0[r10]
	ld.w	8[r6], r8
	st.w	r8, 0[r10]
	ld.w	12[r6], r9
	st.w	r9, 0[r10]
	addi	16, r6, r6		/* NOT `add 16,r6` -- 5-bit signed imm,
					 * see the fill loop's note above       */
	add	-8, r7
	cmp	8, r7
	bge	.Lblast
	/* 2026-10 span clearing: nwords is now any count >= 1 (a post's own
	 * pair words, not the whole column). The 0..7 remaining words go one
	 * at a time through the port. */
.Lblast_tail:
	cmp	0, r7
	ble	.Lblast_done
	ld.h	0[r6], r8
	out.h	r8, 0x604[r0]
	add	2, r6
	add	-1, r7
	br	.Lblast_tail
.Lblast_done:
	jmp	[r31]
