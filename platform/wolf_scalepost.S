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
 * ScalePost_Blast requires nwords to be a nonzero multiple of 8 (it is
 * viewheight/2 = 120).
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
	.global	_ScalePost_Zero

_ScalePost_Build:
	/* r6=botrow  r7=toprow  r8=ywcount  r9=yd
	   stack: 0[sp]=texptr  4[sp]=remaining  8[sp]=row_start(unused)
	          12[sp]=dst
	   returns: the number of BAND words emitted, in r10.

	   2026-07-23, ZERO-FILL ELISION: this routine no longer emits the
	   column's floor/ceiling zero words at all -- neither to KRAM nor to
	   the RAM buffer. It emits only the WALL BAND: the run of pair words
	   containing at least one wall texel. The caller pre-seeks the KRAM
	   write cursor to the band's first word (colbase + (botrow >> 1),
	   increment -1) and uses the returned word count to drive both
	   ScalePost_Blast and the per-column delta clears -- see ScalePost()
	   in src/wl_draw.c for why the elided words are already zero.

	   Note the band's two boundary words are still emitted HERE, not by a
	   fill: if botrow is even, the word holding row botrow also holds the
	   fill row botrow+1, and the texel path enters at .Lt_even with
	   pending = 0, so it writes (texel << 8) | 0 -- correct. The same
	   holds at the top via .Lex_pending's closing (0 << 8) | pending.
	   Every word this routine writes therefore contains a texel, and
	   every word it skips is entirely floor/ceiling. */
	ld.w	0[sp], r11		/* r11 = texptr                          */
	ld.w	4[sp], r12		/* r12 = remaining                       */
	ld.w	12[sp], r16		/* r16 = dst (RAM word buffer)           */
	mov	r16, r17		/* r17 = dst base, for the band count    */

	/* ---- texture-section entry ----
	 * r10 becomes row MINUS toprow, not the raw row. The loop's two
	 * "have we reached the top of the post yet" tests were each a
	 * `add -1,r10 / cmp r7,r10 / filler / Bcc` quartet; biasing the
	 * counter lets the ADD's own flags drive the branch, dropping both
	 * CMPs (2 of 21 instructions per emitted word, in the hottest loop in
	 * the program). The exits convert back with `add r7, r10` -- r7
	 * (toprow) is never modified, and .Lskip_tex biases itself the same
	 * way so both paths reach the shared exits with the same convention. */
.Ltex_entry:
	mov	r6, r10			/* row = botrow                          */
	mov	r0, r18			/* pending = 0 (meaningful iff botrow is
					   even: the bottom fill's odd byte)     */
	cmp	0, r12			/* remaining <= 0: no texture at all     */
	ble	.Lskip_tex
	ld.b	0[r11], r13
	andi	0xff, r13, r14		/* r14 = col                             */
	cmp	r7, r10			/* botrow < toprow: loop never runs      */
	blt	.Lskip_tex
	sub	r7, r10			/* r10 = row - toprow (>= 0 from here)   */
	andi	1, r6, r15
	cmp	0, r15
	bne	.Lt_odd			/* botrow odd -> open a fresh word       */
	br	.Lt_even		/* botrow even -> complete pending(=0)   */

	/* No texel run at all: every row of this column is floor/ceiling, so
	 * the band is EMPTY and nothing is written. (Before zero-fill elision
	 * this path dispatched into the shared fill to zero rows botrow..0;
	 * those words are now left to the caller's delta clear.) */
.Lskip_tex:
	mov	r0, r10			/* return 0 band words                   */
	jmp	[r31]

	/* ---- wall-texel stepper, unrolled 2x by row parity ---- */
.Lt_odd:				/* emit ODD row: stash the low byte      */
	mov	r14, r18		/* pending = col                          */
	addi	-32, r8, r8		/* ywcount -= TEXTURESIZE/2; sets flags   */
	mov	r16, r16		/* filler (dodges ADD->Bcc flag stall)    */
	bgt	.Lt_odd_nrf		/* ywcount > 0: same texel next row       */
.Lt_odd_rf:
	add	-1, r11			/* texptr--                               */
	add	-1, r12			/* remaining--                            */
	add	r9, r8			/* ywcount += yd; sets flags              */
	mov	r16, r16		/* filler                                 */
	ble	.Lt_odd_rf		/* ywcount <= 0: keep stepping (do-while) */
	cmp	0, r12
	mov	r16, r16		/* filler                                 */
	ble	.Lex_odd_exh		/* texture exhausted after the stash      */
	ld.b	0[r11], r13
	andi	0xff, r13, r14		/* col = *texptr                          */
.Lt_odd_nrf:
	add	-1, r10			/* row-- (now even); sets flags           */
	mov	r16, r16		/* filler (dodges ADD->Bcc flag stall)    */
	blt	.Lex_pending		/* row < toprow, pending byte open        */

.Lt_even:				/* emit EVEN row: pack and write the word */
	mov	r14, r15
	shl	8, r15
	or	r18, r15		/* word = (col<<8) | pending              */
	st.h	r15, 0[r16]
	out.h	r15, 0x604[r0]
	add	2, r16
	addi	-32, r8, r8		/* ywcount -= TEXTURESIZE/2; sets flags   */
	mov	r16, r16		/* filler                                 */
	bgt	.Lt_even_nrf
.Lt_even_rf:
	add	-1, r11
	add	-1, r12
	add	r9, r8
	mov	r16, r16		/* filler                                 */
	ble	.Lt_even_rf
	cmp	0, r12
	mov	r16, r16		/* filler                                 */
	ble	.Lex_even_exh		/* exhausted with the word complete       */
	ld.b	0[r11], r13
	andi	0xff, r13, r14
.Lt_even_nrf:
	add	-1, r10			/* row-- (now odd); sets flags            */
	mov	r16, r16		/* filler                                 */
	bge	.Lt_odd
	br	.Lex_fresh		/* row < toprow, word complete            */

	/* Texture-exhausted exits: mirror the old "row not decremented on
	 * break" semantics -- the visible zero fill still covers exactly rows
	 * (row-1)..0 (see the header comment on the dropped padding write). */
.Lex_odd_exh:
	add	-1, r10			/* next-to-emit = the even row below      */
	br	.Lex_pending
.Lex_even_exh:
	add	-1, r10			/* next-to-emit = the odd row below       */
	br	.Lex_fresh

	/* ---- band exits: the top zero-fill is elided, so both paths just
	 * return the band's word count. .Lex_pending still owes ONE write --
	 * the word that holds the final texel in its low byte and a
	 * floor/ceiling row in its high byte -- which belongs to the band. */
.Lex_pending:				/* r10 = next row - toprow, EVEN row      */
	st.h	r18, 0[r16]		/* close the word: (0<<8) | pending       */
	out.h	r18, 0x604[r0]
	add	2, r16
	/* fall through */

.Lex_fresh:				/* word already complete                  */
.Lret:
	mov	r16, r10
	sub	r17, r10		/* bytes written into the RAM buffer      */
	shr	1, r10			/* -> band words (the return value)       */
	jmp	[r31]

/* ---------------------------------------------------------------------------
 * void ScalePost_Blast(const unsigned short *src, int nwords)
 *
 * Stream a column built by ScalePost_Build into KRAM through the already-seeked
 * write cursor (caller does FB_at(start, -1)). Reads the buffer 32 bits at a
 * time -- src is 4-byte aligned and the low half is the earlier word, which is
 * the one that must be emitted first.
 *
 * nwords is the BAND word count returned by ScalePost_Build, so since
 * zero-fill elision it is an arbitrary count >= 0, not the old fixed
 * viewheight/2. Three tiers: an 8-word unrolled bulk loop, a 2-word pair
 * loop, and a single-word ld.h/out.h tail for an odd count. src stays
 * 4-byte aligned through both loops (each consumes a whole multiple of 4
 * bytes), so the ld.w pair reads never straddle.
 *
 * Leaf; uses only r6..r10, all caller-saved.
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
.Lblast:
	cmp	8, r7
	blt	.Lblast_pairs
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
	br	.Lblast

.Lblast_pairs:
	cmp	2, r7
	blt	.Lblast_odd
	ld.w	0[r6], r8
	st.w	r8, 0[r10]
	add	4, r6
	add	-2, r7
	br	.Lblast_pairs

.Lblast_odd:
	cmp	0, r7
	ble	.Lblast_ret
	ld.h	0[r6], r8
	out.h	r8, 0x604[r0]
.Lblast_ret:
	jmp	[r31]

/* ---------------------------------------------------------------------------
 * void ScalePost_Zero(int nwords)
 *
 * Write `nwords` zero (index-0 = colour-key) pair words through the
 * already-seeked KRAM write cursor. This is the delta clear that zero-fill
 * elision replaced the per-column floor/ceiling fill with: it runs only over
 * the words a PREVIOUS frame's wall band covered in this page and this
 * frame's does not -- see ScalePost() in src/wl_draw.c.
 *
 * Same three tiers as Blast. There is no RAM-buffer store to alternate with
 * here, so consecutive ST.W do pay the V810's back-to-back-store +1 (see the
 * note in ScalePost_Build); paired ST.W is still ahead of per-word out.h
 * (~8.8 vs ~9.8 cycles/word) because it halves the instruction count.
 *
 * NOT in .wolf_draw_hot: since the clear became its own frame phase
 * (ViewClearDeltas), this routine never runs interleaved with the band
 * writes, so it has no claim on the draw cluster's 1 KB budget -- and
 * leaving it there pushed the cluster over its link-time ASSERT.
 *
 * Leaf; uses only r6..r7, both caller-saved.
 * ------------------------------------------------------------------------ */
	.section .text.ScalePost_Zero, "ax"
	.align 2
_ScalePost_Zero:
	/* r6 = nwords (>= 0) */
	movhi	0xBC00, r0, r7		/* r7 = KRAM direct-write window        */
.Lzero:
	cmp	8, r6
	blt	.Lzero_pairs
	st.w	r0, 0[r7]
	st.w	r0, 0[r7]
	st.w	r0, 0[r7]
	st.w	r0, 0[r7]
	add	-8, r6
	br	.Lzero

.Lzero_pairs:
	cmp	2, r6
	blt	.Lzero_odd
	st.w	r0, 0[r7]
	add	-2, r6
	br	.Lzero_pairs

.Lzero_odd:
	cmp	0, r6
	ble	.Lzero_ret
	out.h	r0, 0x604[r0]
.Lzero_ret:
	jmp	[r31]
