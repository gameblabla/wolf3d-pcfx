/* wolf_scalepost.S -- hand-scheduled V810 replacement for ScalePost's hottest
 * code (src/wl_draw.c): the per-column zero-fill / wall-texel-stepper / zero-
 * fill sequence, as ONE leaf routine, ONE call, ONE return, per column.
 *
 * 2026-10 (c8): the stepper itself is gone from here. Its row -> texel walk
 * depends only on the post's height, so wl_draw.c builds it once per height
 * as a table of texel indices (WALL ROW TABLES) and ScalePost_BuildTab below
 * reads it. The history that follows describes the stepper and the packing
 * conventions it established, which BuildTab keeps word for word.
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
	/* c9: every routine below sits in a section of its own (.wolf_hot.*) so
	 * platform/pcfx_hot.ld can put each at a chosen address -- see the HOT
	 * CODE LAYOUT comment there. */
	.global	_ScalePost_BuildTab
	.global	_ScalePost_BuildTabStore
	.global	_ScalePost_Blast

/* ---------------------------------------------------------------------------
 * void ScalePost_BuildTab(const unsigned char *tab, int nwords,
 *                         const unsigned char *src, unsigned short *dst)
 *
 * 2026-10 (c8): the ywcount/yd stepper that used to be here (ScalePost_Build
 * and ScalePost_BuildSpan, see git history) worked out, row by row, which
 * texel of the column lands on each screen row. That walk depends only on
 * the post's height, so src/wl_draw.c now runs it once per height
 * (ScalePost_BuildSlow, the same arithmetic in C) and keeps the result as a
 * table of texel INDICES; this routine just reads it: per TWO pair words,
 * one ld.w for the four indices, four ld.b for the texels, pack, out.h.
 * No per-row stepping, no texel-advance loop. The words, their order and
 * the cursor walk are exactly what the stepper produced (frame-hash checked
 * against it, notes with c8).
 *
 * tab (see wl_draw.c, WALL ROW TABLES), in emission order, bottom up:
 *   [0]   texel index of a lone even bottom row, or 0xFF (-1 as ld.b)
 *   [1]   texel index of a lone odd top row, or 0xFF
 *   [2,3] padding
 *   [4..] (odd row, even row) index pairs, one per whole pair word;
 *         tab is 4-byte aligned, so the pairs are too
 * nwords = the post's pair words, (botrow>>1)-(toprow>>1)+1, >= 1; the
 * whole pairs are nwords minus the lone rows present.
 * The caller has seeked the KRAM cursor to pair botrow>>1, increment -1.
 * dst: NULL for a one-column post (the common case while turning: nothing
 * replays it); otherwise every word also goes to dst[0..nwords-1] for
 * ScalePost_Blast to replay into the post's other columns.
 *
 * Indices are 0..63, so neither ld.b's nor ld.w's sign extension touches
 * them; texels can be >= 0x80, so the LOW texel of each word is masked and
 * the high one is shifted into place (its sign bits land above bit 15,
 * which out.h/st.h never write).
 * Scheduling: each loop's counter ADD is the last flag writer before its
 * BGT, with only flag-neutral st.h/out.h between; a filler MOV sits between
 * every other flag writer and its branch (V810 2-cycle flag-forwarding
 * stall). The two out.h of a no-store pass are split by the second word's
 * packing (back-to-back OUTs pay +1..+3); in the store variant st.h and
 * out.h alternate (different op classes, no penalty -- measured 2026-07-23,
 * see git history of the old fill loop).
 *
 * c9: FOUR pair words (eight rows) per pass in both loops: two ld.w for the
 * eight indices, then the eight texel loads, then pack and write. Same words
 * in the same order. Against two per pass: fewer loop branches, and the
 * table/texture alternation (each switch between them is a different DRAM
 * page) happens once per eight rows instead of once per four. A remainder
 * of 0..3 pairs goes through a one-pair loop. The store variant is its own
 * section (_ScalePost_BuildTabStore, reached with jr), so the layout can put
 * it apart from the no-store path -- see platform/pcfx_hot.ld.
 *
 * Leaf; r6..r19 only, all caller-saved (see REGISTER SAFETY above).
 * ------------------------------------------------------------------------ */
	/* ---- store variant: posts wider than one column -----------------
	 * entered from below with r6 -> pairs, r7 = whole pairs, r8 = src,
	 * r9 = dst (lone bottom already stored), r11 = lone top index */
	.section .wolf_hot.ScalePost_BuildTabStore, "ax"
	.align 2
_ScalePost_BuildTabStore:
	mov	r7, r10
	shr	2, r10			/* r10 = groups of four whole pairs        */
	mov	r16, r16
	be	.Lbt_s_one
.Lbt_s4:
	ld.w	0[r6], r12		/* pairs 0,1: lo0 | hi0<<8 | lo1<<16 | hi1<<24 */
	ld.w	4[r6], r13		/* pairs 2,3                               */
	add	8, r6
	add	8, r9
	andi	0xff, r12, r14		/* lo0                                     */
	shr	8, r12
	andi	0xff, r12, r15		/* hi0                                     */
	shr	8, r12
	andi	0xff, r12, r16		/* lo1                                     */
	shr	8, r12			/* hi1                                     */
	andi	0xff, r13, r17		/* lo2                                     */
	shr	8, r13
	andi	0xff, r13, r18		/* hi2                                     */
	shr	8, r13
	andi	0xff, r13, r19		/* lo3                                     */
	shr	8, r13			/* hi3                                     */
	add	r8, r14
	add	r8, r15
	add	r8, r16
	add	r8, r12
	add	r8, r17
	add	r8, r18
	add	r8, r19
	add	r8, r13
	ld.b	0[r14], r14
	ld.b	0[r15], r15
	ld.b	0[r16], r16
	ld.b	0[r12], r12
	ld.b	0[r17], r17
	ld.b	0[r18], r18
	ld.b	0[r19], r19
	ld.b	0[r13], r13
	andi	0xff, r14, r14
	shl	8, r15
	or	r14, r15		/* word 0                                  */
	st.h	r15, -8[r9]
	out.h	r15, 0x604[r0]
	andi	0xff, r16, r16
	shl	8, r12
	or	r16, r12		/* word 1                                  */
	st.h	r12, -6[r9]
	out.h	r12, 0x604[r0]
	andi	0xff, r17, r17
	shl	8, r18
	or	r17, r18		/* word 2                                  */
	st.h	r18, -4[r9]
	out.h	r18, 0x604[r0]
	andi	0xff, r19, r19
	shl	8, r13
	or	r19, r13		/* word 3                                  */
	add	-1, r10
	st.h	r13, -2[r9]
	out.h	r13, 0x604[r0]
	bgt	.Lbt_s4
.Lbt_s_one:
	andi	3, r7, r17		/* 0..3 whole pairs left                   */
	mov	r16, r16
	be	.Lbt_s_top
.Lbt_s1:
	ld.h	0[r6], r12
	add	2, r6
	add	2, r9
	andi	0xff, r12, r13
	shr	8, r12
	add	r8, r13
	add	r8, r12
	ld.b	0[r13], r13
	ld.b	0[r12], r12
	andi	0xff, r13, r13
	shl	8, r12
	or	r13, r12
	add	-1, r17
	st.h	r12, -2[r9]
	out.h	r12, 0x604[r0]
	bgt	.Lbt_s1
.Lbt_s_top:
	cmp	0, r11
	mov	r16, r16
	blt	.Lbt_s_done
	add	r8, r11
	ld.b	0[r11], r11
	andi	0xff, r11, r11		/* odd row low; even partner above = 0     */
	st.h	r11, 0[r9]
	out.h	r11, 0x604[r0]
.Lbt_s_done:
	jmp	[r31]
	.size	_ScalePost_BuildTabStore, .-_ScalePost_BuildTabStore

/* ---------------------------------------------------------------------------
 * void ScalePost_Blast(const unsigned short *src, int nwords)
 *
 * Stream a column built by ScalePost_BuildTab into KRAM through the already-seeked
 * write cursor (caller does FB_at(start, -1)). Reads the buffer 32 bits at a
 * time -- src is 4-byte aligned and the low half is the earlier word, which is
 * the one that must be emitted first -- and is unrolled 4 words deep, so the
 * per-word cost is one out.h plus ~0.4 of an instruction. nwords must be a
 * nonzero multiple of 8 (it is viewheight/2 = 120).
 *
 * Leaf; uses only r6..r9, all caller-saved.
 * ------------------------------------------------------------------------ */
	.section .wolf_hot.ScalePost_Blast, "ax"
	.align 2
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
	/* c11: the count runs as nwords - 8 so the loop's own decrement sets
	 * the flags its branch reads, with stores between (no flag stall); the
	 * 0..7 words left go out as pairs through the window, an odd last one
	 * through the port. Same words, same order. */
	add	-8, r7			/* nwords - 8                           */
	nop
	blt	.Lblast_tail
.Lblast:
	ld.w	0[r6], r8
	st.w	r8, 0[r10]
	ld.w	4[r6], r9
	st.w	r9, 0[r10]
	ld.w	8[r6], r8
	st.w	r8, 0[r10]
	ld.w	12[r6], r9
	add	-8, r7
	st.w	r9, 0[r10]
	movea	16, r6, r6
	bge	.Lblast
.Lblast_tail:
	add	8, r7			/* 0..7 words left                      */
	mov	r7, r11
	shr	1, r11			/* pairs                                */
	nop
	be	.Lblast_odd
.Lblast_pair:
	ld.w	0[r6], r8
	add	-1, r11
	st.w	r8, 0[r10]		/* two words, low half first            */
	movea	4, r6, r6
	bgt	.Lblast_pair
.Lblast_odd:
	andi	1, r7, r7
	nop
	be	.Lblast_done
	ld.h	0[r6], r8
	out.h	r8, 0x604[r0]
.Lblast_done:
	jmp	[r31]
	.size	_ScalePost_Blast, .-_ScalePost_Blast

	.section .wolf_hot.ScalePost_BuildTab, "ax"
	.align 2
_ScalePost_BuildTab:
	/* r6 = tab  r7 = nwords  r8 = src  r9 = dst or NULL */
	ld.b	0[r6], r10		/* lone bottom (even) row's index, -1 none */
	ld.b	1[r6], r11		/* lone top (odd) row's index, -1 none     */
	add	4, r6			/* r6 -> whole pairs                       */
	cmp	0, r10
	mov	r16, r16
	blt	.Lbt_nobot
	add	r8, r10
	ld.b	0[r10], r10		/* texel                                   */
	add	-1, r7
	shl	8, r10			/* even row high; odd partner below = 0    */
	out.h	r10, 0x604[r0]
	cmp	0, r9
	mov	r16, r16
	be	.Lbt_nobot
	st.h	r10, 0[r9]
	add	2, r9
.Lbt_nobot:
	cmp	0, r11
	mov	r16, r16
	blt	.Lbt_cnt
	add	-1, r7			/* the lone top row is not a whole pair    */
.Lbt_cnt:
	cmp	0, r9
	mov	r16, r16
	be	.Lbt_nostore
	jr	_ScalePost_BuildTabStore	/* (own section: out of a Bcc's reach) */
.Lbt_nostore:
	/* ---- no-store path: one-column posts ---- */
	mov	r7, r10
	shr	2, r10			/* r10 = groups of four whole pairs        */
	mov	r16, r16
	be	.Lbt_n_one
.Lbt_n4:
	ld.w	0[r6], r12		/* pairs 0,1: lo0 | hi0<<8 | lo1<<16 | hi1<<24 */
	ld.w	4[r6], r13		/* pairs 2,3                               */
	add	8, r6
	andi	0xff, r12, r14		/* lo0                                     */
	shr	8, r12
	andi	0xff, r12, r15		/* hi0                                     */
	shr	8, r12
	andi	0xff, r12, r16		/* lo1                                     */
	shr	8, r12			/* hi1                                     */
	andi	0xff, r13, r17		/* lo2                                     */
	shr	8, r13
	andi	0xff, r13, r18		/* hi2                                     */
	shr	8, r13
	andi	0xff, r13, r19		/* lo3                                     */
	shr	8, r13			/* hi3                                     */
	add	r8, r14
	add	r8, r15
	add	r8, r16
	add	r8, r12
	add	r8, r17
	add	r8, r18
	add	r8, r19
	add	r8, r13
	ld.b	0[r14], r14
	ld.b	0[r15], r15
	ld.b	0[r16], r16
	ld.b	0[r12], r12
	ld.b	0[r17], r17
	ld.b	0[r18], r18
	ld.b	0[r19], r19
	ld.b	0[r13], r13
	andi	0xff, r14, r14
	shl	8, r15
	or	r14, r15		/* word 0                                  */
	out.h	r15, 0x604[r0]
	andi	0xff, r16, r16
	shl	8, r12
	or	r16, r12		/* word 1                                  */
	out.h	r12, 0x604[r0]
	andi	0xff, r17, r17
	shl	8, r18
	or	r17, r18		/* word 2                                  */
	out.h	r18, 0x604[r0]
	andi	0xff, r19, r19
	shl	8, r13
	or	r19, r13		/* word 3                                  */
	add	-1, r10
	out.h	r13, 0x604[r0]
	bgt	.Lbt_n4
.Lbt_n_one:
	andi	3, r7, r17		/* 0..3 whole pairs left                   */
	mov	r16, r16
	be	.Lbt_n_top
.Lbt_n1:
	ld.h	0[r6], r12
	add	2, r6
	andi	0xff, r12, r13
	shr	8, r12
	add	r8, r13
	add	r8, r12
	ld.b	0[r13], r13
	ld.b	0[r12], r12
	andi	0xff, r13, r13
	shl	8, r12
	or	r13, r12
	add	-1, r17
	out.h	r12, 0x604[r0]
	bgt	.Lbt_n1
.Lbt_n_top:
	cmp	0, r11
	mov	r16, r16
	blt	.Lbt_n_done
	add	r8, r11
	ld.b	0[r11], r11
	andi	0xff, r11, r11		/* odd row low; even partner above = 0     */
	out.h	r11, 0x604[r0]
.Lbt_n_done:
	jmp	[r31]
	.size	_ScalePost_BuildTab, .-_ScalePost_BuildTab


/* ---------------------------------------------------------------------------
 * void ScalePost_ClearOld(uint32_t oldstamp, uint32_t col0,
 *                         uint32_t newstamp, unsigned lastpair)
 *
 * 2026-10 (c9): span clearing's per-column zeroing, moved here from C
 * (src/wl_draw.c used to carry it as a noinline function in plain .text).
 * Same writes in the same order: zero the pair words the column held before
 * (old stamp's range; the whole column [0, lastpair] if the old stamp is not
 * valid) that the new post does not cover -- below the post first, then
 * above it; for an empty new post, the old range in one run. Each run is one
 * cursor seek (pair `last`, increment -1), then zero pairs through the
 * 0xBC000000 window (two KRAM words per st.w), a last odd word through the
 * port -- exactly ScalePost_ZeroPairs.
 *
 * Why asm: it is called once per redrawn column from DrawPosts' column
 * loop, and from plain .text (as C) it landed on the same 1 KB icache lines
 * as that loop: pcfxemu charged the pair of them ~12,000 misses a frame while
 * turning. platform/pcfx_hot.ld places it with the rest of the draw phase --
 * see the HOT CODE LAYOUT comment there.
 *
 * 2026-10 (c11): the two runs are written out (no run loop), every branch
 * has a flag-neutral instruction between it and the instruction that set
 * its flags (the V810's 2-cycle flag stall), and the seek's out.w no longer
 * follows an out directly. `lastpair` is no longer read from r9: it is
 * needed only when the old record is invalid (rare), and is then worked out
 * here from viewheight -- (viewheight - 1) >> 1, the value every caller
 * passed. DrawPosts (wolf_drawposts.S) uses the register it frees.
 *
 * Stamp layout (src/wl_def.h): bit 0 valid, pair range first = bits 2-8,
 * last = bits 9-15; an empty post is first 0x7f, last 0 (first > last).
 * Leaf; r6..r19 only, all caller-saved.
 * ------------------------------------------------------------------------ */
	/* One zeroing run, pairs \hi down to \lo (nothing when hi < lo): seek
	 * pair col0 + hi with increment -1, zero pairs two KRAM words per st.w
	 * through the window (r6), an odd last word through the port.
	 * In: r7 col0, r18 0x8003FFFF, r19 increment field, r6 window.
	 * Clobbers r8, r14, r15, r16, r17 (not r10..r13: run 2 needs them). */
	.macro	ZERO_RUN tag
	cmp	r14, r15
	mov	r15, r8
	blt	.Lz\tag\()_done
	add	r7, r8			/* col0 + hi                               */
	and	r18, r8
	or	r19, r8
	sub	r14, r15		/* words - 1                               */
	mov	13, r16			/* KRAMWA                                  */
	out.h	r16, 0x600[r0]
	mov	14, r17			/* KRAMWD                                  */
	out.w	r8, 0x604[r0]
	add	-1, r15			/* words - 2                               */
	out.h	r17, 0x600[r0]
	blt	.Lz\tag\()_odd
.Lz\tag\()_2:
	add	-2, r15
	st.w	r0, 0[r6]		/* two zero words                          */
	bge	.Lz\tag\()_2
.Lz\tag\()_odd:
	cmp	-1, r15			/* -1: one word left, -2: none             */
	mov	r15, r8
	bne	.Lz\tag\()_done
	out.h	r0, 0x604[r0]
.Lz\tag\()_done:
	.endm

	.section .wolf_hot.ScalePost_ClearOld, "ax"
	.align 2
	.global	_ScalePost_ClearOld
_ScalePost_ClearOld:
	/* r6 = oldstamp  r7 = col0  r8 = newstamp  (r9 not read) */
	shr	2, r8
	andi	0x7f, r8, r10		/* r10 = nfirst                            */
	shr	7, r8
	andi	0x7f, r8, r11		/* r11 = nlast                             */
	andi	1, r6, r12		/* old record valid?                       */
	movhi	0x8004, r0, r18
	be	.Lco_all
	shr	2, r6
	andi	0x7f, r6, r12		/* r12 = ofirst                            */
	shr	7, r6
	andi	0x7f, r6, r13		/* r13 = olast                             */
	cmp	r12, r13
	movea	-1, r18, r18		/* r18 = 0x8003FFFF: address + page bit    */
	bge	.Lco_have
	jmp	[r31]			/* olast < ofirst: the column held nothing */
.Lco_all:
	movhi	hi(_viewheight), r0, r13
	ld.w	lo(_viewheight)[r13], r13
	mov	0, r12			/* ofirst = 0                              */
	add	-1, r13
	shr	1, r13			/* olast = lastpair                        */
	movea	-1, r18, r18
.Lco_have:
	/* r12 = ofirst <= r13 = olast */
	movhi	0x0FFC, r0, r19		/* r19 = increment -1 in KRAMWA's field    */
	cmp	r10, r11
	movhi	0xBC00, r0, r6		/* r6 = KRAM direct-write window           */
	blt	.Lco_empty		/* nlast < nfirst: the new post is empty   */
	/* run 1, below the post: [max(ofirst, nlast + 1), olast] */
	add	1, r11
	mov	r12, r14
	cmp	r12, r11
	mov	r13, r15
	blt	1f
	mov	r11, r14
1:	ZERO_RUN 1
	/* run 2, above it: [ofirst, min(olast, nfirst - 1)]
	 * (either run is empty, hi < lo, when the old range does not reach past
	 * the post on that side; signed compares, values are 0..128 or -1) */
	add	-1, r10
	mov	r12, r14
	cmp	r13, r10
	mov	r13, r15
	bgt	.Lco_run2
	mov	r10, r15
.Lco_run2:
	ZERO_RUN 2
	jmp	[r31]
.Lco_empty:
	mov	r12, r14		/* empty post: zero [ofirst, olast], once  */
	mov	r13, r15
	br	.Lco_run2
	.size	_ScalePost_ClearOld, .-_ScalePost_ClearOld
