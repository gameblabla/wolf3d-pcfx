/* wolf_memclear.S -- hand-scheduled V810 fast zero-fill for main-RAM buffers
 * (as opposed to platform/wolf_scalepost.S's KRAM/OUT_H fills).
 *
 * BENCH=1 headless profiling (bench/movement.cmds, PROFILE=1 build) turned
 * up `memset(spotvis, 0, MAPAREA)` (src/wl_draw.c's ThreeDRefresh, called
 * once per rendered frame to clear the MAPSIZE*MAPSIZE sprite-visibility
 * grid before ray casting) as a genuinely recurring per-frame cost that
 * doesn't show up until the gameplay/movement window of the bench -- a
 * --frames 1300 vs --frames 4350 profile A/B shows its cycle count only
 * accumulates in the extra 3050 fields, unlike e.g. the CD/SCSI boot-load
 * activity elsewhere in the same profile (fully flat between those two
 * runs -- a one-time cost, not a recurring one). At MAPAREA=4096 bytes
 * (1024 words) this measured ~16660 cycles/field (~4.65% of the whole
 * field budget) via v810-gcc 4.9.4's generic libc memset, presumably a
 * naive byte-store loop with per-byte bounds checking -- worth a
 * dedicated word-store routine given spotvis[MAPSIZE][MAPSIZE] (a `bool`
 * array) is naturally word-aligned (MAPSIZE*MAPSIZE is a multiple of 4).
 *
 * Same unrolled-8x shape as platform/wolf_scalepost.S's zero-fill loops,
 * ST.W to a moving pointer instead of OUT_H to the fixed KRAM port.
 *
 * C signature:  void mem_zero_words_fast(void *dst, int nwords);
 * v810-gcc ABI: args in r6 (dst), r7 (nwords); no return value. Leaf
 * function, no frame. r6-r15 are caller-saved on this ABI (see
 * lz4_depack.S), so nothing here needs to be preserved. nwords<=0 is a
 * safe no-op. `dst` must be word-aligned (true for every current caller).
 */
	.text
	.align 2
	.global	_mem_zero_words_fast

_mem_zero_words_fast:
	/* r6 = dst (advances), r7 = nwords */
.Lmz_bulk:
	cmp	8, r7
	blt	.Lmz_tailcheck
	st.w	r0, 0[r6]
	st.w	r0, 4[r6]
	st.w	r0, 8[r6]
	st.w	r0, 12[r6]
	st.w	r0, 16[r6]
	st.w	r0, 20[r6]
	st.w	r0, 24[r6]
	st.w	r0, 28[r6]
	addi	32, r6, r6		/* NOT `add 32, r6`: V810's short ADD reg,imm
					 * is a 5-bit SIGNED immediate (-16..15) --
					 * 32 silently encodes as 0 (32 mod 32), so
					 * r6 never advanced and every "bulk" pass
					 * re-zeroed the SAME first 32 bytes forever
					 * (v810-as accepted it with no range error).
					 * addi's 16-bit immediate actually fits 32.
					 * Confirmed via v810-objdump on the broken
					 * build: `add 32, r6` disassembled back as
					 * `add 0, r6` -- caught because it left the
					 * DrawHUD ammo-digit tile-CG un-cleared past
					 * its first tile, so every changed digit got
					 * blitted on top of every previous one
					 * instead of onto a blank strip (hud_strip_
					 * blit only writes non-transparent source
					 * pixels, never clears -- see wl_agent.c). */
	add	-8, r7
	br	.Lmz_bulk

.Lmz_tailcheck:
	cmp	0, r7
	ble	.Lmz_done
.Lmz_tail:
	st.w	r0, 0[r6]
	add	4, r6
	add	-1, r7
	bgt	.Lmz_tail

.Lmz_done:
	jmp	[r31]
