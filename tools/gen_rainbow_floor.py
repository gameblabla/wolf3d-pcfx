#!/usr/bin/env python3
"""gen_rainbow_floor.py — build the static PC-FX RAINBOW floor/ceiling asset.

Wolf3D's floor/ceiling used to be flat-color KING KRAM writes every column
(expensive: every KRAM pixel is a KING register OUT). Instead, this emits a
tiny HuC6271 RAINBOW palettized-RLE ("format F3", 7-bit palette index + 1-bit
run-length control -- see pcfxemu/mednafen/pcfx/rainbow_accurate.c's
RAINBOW_Accurate_DecodeBlock, the `else` / RLE branch) stream: 13 blocks of 16
scanlines each (13*16 = WV_VIEW_HEIGHT = 208), each scanline a single 256px
run of one of two fixed RAINBOW palette indices (1 = ceiling, 2 = floor; the
actual colors are programmed into RAINBOW's own VCE palette bank at runtime,
see WV_RainbowSetCeiling in wolf_video.c, so this stream never needs
regenerating when the level's ceiling color changes).

The stream is DMA'd from the CD into KRAM page 1 once at boot (the HuC6271
only decodes CD-DMA'd KRAM data -- CPU KRAM writes do not feed it, confirmed
by doom-pcfx's platform/i_system_pcfx.c rainbow_load_cd() comment) and then
RAINBOW is re-armed every field (a handful of KING register writes, not
per-pixel) to redecode the SAME resident bytes, showing through wherever the
KING BG0 plane is left at palette index 0 (transparent).

Block wire format (RAINBOW_Accurate_DecodeBlock):
  0xFF                    marker
  0xF3                    block_type (plt_shift=1 -> 7-bit index, 1-bit run ctl)
  size_hi size_lo         big-endian; encodes (payload_bytes + 2)
  <payload>                payload_bytes of RLE data
  <8 zero bytes>           BLOCK_PAD, see below

RLE payload, per 256px scanline run using index `idx` (0..127):
  boot = idx << 1               (LSB=0 selects "expand" run-length mode)
  0xFF                           count byte 0xFF -> rle_count = 256 (special-
                                  cased: the decoder eats one more stuffing
                                  byte when the count byte itself reads 0xFF)
  0x00                           the stuffing byte the decoder discards
"""
import argparse

VIEW_HEIGHT = 240            # full WV_SCREEN_HEIGHT plane, not just the 208-row
                              # 3D view -- RAINBOW is a background hardware
                              # layer independent of wall-column drawing, so it
                              # can (and now does) span the whole physical
                              # screen; the VDC HUD strip (rows 208-239) simply
                              # draws opaquely over it on its own tile layer.
BLOCK_LINES = 16
NUM_BLOCKS = VIEW_HEIGHT // BLOCK_LINES
HORIZON = 122                 # dark grey (ceiling) rows 0-121, light grey
                              # (floor) rows 122-239 -- explicit split, no
                              # longer tied to viewheight/2

CEIL_IDX = 1
FLOOR_IDX = 2

# Dummy data between blocks. C6272_2 3.4.2 ("Dummy data") says to insert the
# specified dummy words at stream boundaries and warns they count toward the
# KRAM address, but does not give a count. doom-pcfx settled the count from a
# retail source rather than by inference: Team Innocent's live RAINBOW stream in
# KRAM (save state, KING.RAINBOWKRAMA = 0x227FF, KRAM_Mode = 1, BlockCount = 15)
# carries exactly four zero words after EVERY block, in all 45 blocks of the
# three frames resident at the time. The HuC6271 needs them to flush its input
# buffer between blocks.
#
# We were emitting none, and the symptom is exactly what doom-pcfx's sky showed
# before its own fix (its commit a1ca195): the layer decodes its first strip or
# so and then desynchronises, so most of the screen never gets filled. pcfxemu
# never reproduces it -- RAINBOW_Accurate_DecodeBlock rescans for the next 0xFF
# marker byte at the start of every block, so it simply skips whatever sits
# between them and an unpadded stream parses identically there.
#
# Block starts stay word-aligned with the pad, which is the other retail
# invariant (0 odd block offsets in 1380 measured blocks): the advance from one
# block start to the next is 4 header + 48 payload + 8 pad = 60 bytes, even.
BLOCK_PAD = b"\x00" * 8


def row_run(idx):
    return bytes([(idx << 1) & 0xFF, 0xFF, 0x00])


def build_block(first_row):
    payload = bytearray()
    for r in range(first_row, first_row + BLOCK_LINES):
        payload += row_run(CEIL_IDX if r < HORIZON else FLOOR_IDX)
    size_field = len(payload) + 2
    return (bytes([0xFF, 0xF3, (size_field >> 8) & 0xFF, size_field & 0xFF])
            + bytes(payload) + BLOCK_PAD)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out-bin', required=True)
    ap.add_argument('--out-h', required=True)
    ap.add_argument('--transfer-start', type=int, default=6,
                     help='raster line to trigger the transfer (see doom-pcfx PCFX_SKY_TRANSFER_START)')
    a = ap.parse_args()

    stream = bytearray()
    for b in range(NUM_BLOCKS):
        stream += build_block(b * BLOCK_LINES)

    with open(a.out_bin, 'wb') as f:
        f.write(stream)

    with open(a.out_h, 'w') as f:
        f.write('/* Generated by tools/gen_rainbow_floor.py -- do not edit. */\n')
        f.write('#ifndef WOLF_RAINBOW_FLOOR_H\n#define WOLF_RAINBOW_FLOOR_H\n\n')
        f.write('#define WOLF_RAINBOW_FLOOR_KRAM_WORD 0u\n')
        f.write(f'#define WOLF_RAINBOW_FLOOR_BYTES {len(stream)}u\n')
        f.write(f'#define WOLF_RAINBOW_FLOOR_TRANSFER_START {a.transfer_start}u\n')
        f.write(f'#define WOLF_RAINBOW_FLOOR_BLOCK_COUNT {NUM_BLOCKS}u\n')
        f.write('#define WOLF_RAINBOW_FLOOR_CEIL_INDEX 1u\n')
        f.write('#define WOLF_RAINBOW_FLOOR_FLOOR_INDEX 2u\n')
        f.write('\n#endif\n')

    print(f'RAINBOW floor/ceiling: {NUM_BLOCKS} blocks, {len(stream)} bytes -> {a.out_bin} (CD-embedded) + {a.out_h}')


if __name__ == '__main__':
    main()
