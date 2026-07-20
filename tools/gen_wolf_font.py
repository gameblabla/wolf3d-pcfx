#!/usr/bin/env python3
"""gen_wolf_font.py -- convert Wolf3D's small proportional VGAGRAPH font
(chunk STARTFONT+0) into PC-FX HuC6270 VDC BACKGROUND TILES in 256-COLOUR
combined-VDC mode, matching doom-pcfx's tools/gen_pcfx_font.py output shape
exactly (platform/pcfx_text.c -- adapted near-verbatim from doom-pcfx's
version for this port -- #include "pcfx_font.h" expecting those symbols).

256-COLOUR BG TILES combine BOTH HuC6270 VDCs (same king.c VDC_PIXELMIX
contract as the weapon sprites / gen_wolf_weapons.py):
    combined_index = (VDC0.pixel4bpp << 4) | VDC1.pixel4bpp
    the pixel is TRANSPARENT iff VDC1's low nibble is 0 (KING shows through)
    the BG-combine only triggers when VDC1's BAT entry carries palette-bank
    bit3 (0x8); the C side sets that in the BAT.

Wolf3D's font glyphs are 1bpp masks (id_vh.h fontstruct + VWB_DrawPropString:
a non-zero glyph byte is drawn using the caller's `fontcolor`, not an indexed
palette entry), unlike Doom's patch-format glyphs which already carry a
PLAYPAL index per pixel. To reuse the exact same combined-VDC contract (so
this font shares the KING scene palette and fades for free, like doom-pcfx's
font), every opaque glyph pixel is painted with a single fixed WHITE-ish
palette index (picked from Wolf3D's own palette, safe low-nibble != 0) --
see FONT_INDEX below.

HuC6270 BG tile (8x8, 4bpp) VRAM layout mirrors gen_pcfx_font.py exactly:
    word[y]   (y 0..7) = planes 0,1  : low byte = plane0, high byte = plane1
    word[8+y] (y 0..7) = planes 2,3  : low byte = plane2, high byte = plane3
    pixel column x (0..7) uses BIT x of each plane byte (7-x nibble packing).

Emits src/generated/pcfx_font.{h,c}: pat0/pat1 (VDC0/VDC1 tile CG, 16
words/glyph), per-glyph width, and a trailing all-zero BLANK tile.

Usage: tools/gen_wolf_font.py --wl6dir DIR --out src/generated [--wolf4sdl DIR]
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wolf_formats as wf

TILE_W = 8
TILE_H = 8
TILE_WORDS = 16   # per VDC: 8 words planes0/1 + 8 words planes2/3

STARTFONT = 1


def safe_slots():
    return [s for s in range(1, 256) if (s & 0x0F) != 0]


def pick_font_index(pal):
    """Nearest safe (low-nibble != 0) palette slot to pure white -- Wolf3D's
    HUD text/menu text is drawn white (fontcolor=15 in most Wolf4SDL call
    sites), and palette index 15 in wolfpal.inc IS white already."""
    target = (255, 255, 255)
    best, bd = None, 1 << 30
    for s in safe_slots():
        c = pal[s]
        d = (c[0] - target[0]) ** 2 + (c[1] - target[1]) ** 2 + (c[2] - target[2]) ** 2
        if d < bd:
            best, bd = s, d
    return best


def tile_cg(bmp, high):
    """Pack an 8x8 opacity mask (bmp[y][x] = 0/1) into one VDC's 16-word tile
    CG, all set bits carrying the SAME fixed `idx` nibble (see pick_font_index)."""
    cg = [0] * TILE_WORDS
    for y in range(TILE_H):
        w01 = 0; w23 = 0
        for x in range(TILE_W):
            if not bmp[y][x]:
                continue
            nib = high
            if nib & 1: w01 |= 1 << (7 - x)
            if nib & 2: w01 |= 1 << (15 - x)
            if nib & 4: w23 |= 1 << (7 - x)
            if nib & 8: w23 |= 1 << (15 - x)
        cg[y] = w01
        cg[8 + y] = w23
    return cg


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--wl6dir', required=True)
    ap.add_argument('--out', default='src/generated')
    ap.add_argument('--wolf4sdl', default=None)
    args = ap.parse_args()

    wolf4sdl = args.wolf4sdl or os.path.join(args.wl6dir, 'Wolf4SDL')
    if not os.path.isdir(wolf4sdl):
        wolf4sdl = os.path.join(os.path.dirname(os.path.abspath(args.wl6dir)), 'Wolf4SDL')
    pal = wf.read_gamepal(wolf4sdl)
    font_idx = pick_font_index(pal)
    hi_nib = (font_idx >> 4) & 0xF
    lo_nib = font_idx & 0xF
    print('font palette index: %d (rgb %s), nibble hi=%d lo=%d' % (font_idx, pal[font_idx], hi_nib, lo_nib))

    vg = wf.VgaGraph(os.path.join(args.wl6dir, 'VGAHEAD.WL6'), os.path.join(args.wl6dir, 'VGADICT.WL6'),
                      os.path.join(args.wl6dir, 'VGAGRAPH.WL6'), 149)
    font_raw = vg.chunk(STARTFONT)
    font = wf.WolfFont(font_raw)

    # Dense glyph range: platform/pcfx_text.c indexes pcfx_font_pat0 directly
    # by (ch - PCFX_FONT_FIRST), so the emitted table must be contiguous with
    # no holes. Find the first/last present glyph (width > 0) and fill any
    # gap in between with blank (width TILE_W) tiles.
    present = [ch for ch in range(256) if font.width[ch] > 0]
    if not present:
        raise SystemExit('font chunk has no glyphs')
    first, last = min(present), max(present)
    count = last - first + 1
    print('font: height=%d, glyphs %d..%d (%d slots, %d present)'
          % (font.height, first, last, count, len(present)))

    pat0 = []; pat1 = []; widths = []
    for ch in range(first, last + 1):
        gw, gh, rows = font.glyph_bitmap(ch)
        bmp = [[0] * TILE_W for _ in range(TILE_H)]
        if gw > 0:
            for y in range(min(gh, TILE_H)):
                for x in range(min(gw, TILE_W)):
                    if rows[y][x]:
                        bmp[y][x] = 1
        pat0 += tile_cg(bmp, hi_nib)
        pat1 += tile_cg(bmp, lo_nib)
        widths.append(min(gw, TILE_W) if gw > 0 else TILE_W)
    # Trailing BLANK tile (index `count`): all-transparent, for clearing BAT cells.
    pat0 += [0] * TILE_WORDS
    pat1 += [0] * TILE_WORDS

    os.makedirs(args.out, exist_ok=True)
    hpath = os.path.join(args.out, 'pcfx_font.h')
    with open(hpath, 'w') as h:
        h.write('/* GENERATED by tools/gen_wolf_font.py -- do not edit. */\n')
        h.write('#ifndef PCFX_FONT_H\n#define PCFX_FONT_H\n\n')
        h.write('#include <pcfx/types.h>\n\n')
        h.write('#define PCFX_FONT_FIRST     %d  /* ASCII of glyph 0 */\n' % first)
        h.write('#define PCFX_FONT_COUNT     %d\n' % count)
        h.write('#define PCFX_FONT_BLANK     %d  /* index of the all-transparent tile */\n' % count)
        h.write('#define PCFX_FONT_NTILES    %d  /* glyphs + blank */\n' % (count + 1))
        h.write('#define PCFX_FONT_TILE_W    %d\n' % TILE_W)
        h.write('#define PCFX_FONT_TILE_H    %d\n' % TILE_H)
        h.write('#define PCFX_FONT_TILE_WORDS %d  /* per VDC */\n\n' % TILE_WORDS)
        h.write('extern const u16 pcfx_font_pat0[PCFX_FONT_NTILES * PCFX_FONT_TILE_WORDS]; /* VDC0 high nibble */\n')
        h.write('extern const u16 pcfx_font_pat1[PCFX_FONT_NTILES * PCFX_FONT_TILE_WORDS]; /* VDC1 low nibble  */\n')
        h.write('extern const u8  pcfx_font_width[PCFX_FONT_COUNT];\n\n')
        h.write('#endif\n')

    cpath = os.path.join(args.out, 'pcfx_font.c')
    with open(cpath, 'w') as c:
        c.write('/* GENERATED by tools/gen_wolf_font.py -- do not edit. */\n')
        c.write('#include "pcfx_font.h"\n\n')

        def emit(name, words):
            c.write('const u16 %s[%d] = {\n' % (name, len(words)))
            for i in range(0, len(words), 12):
                c.write('  ' + ', '.join('0x%04x' % w for w in words[i:i + 12]) + ',\n')
            c.write('};\n\n')
        emit('pcfx_font_pat0', pat0)
        emit('pcfx_font_pat1', pat1)
        c.write('const u8 pcfx_font_width[PCFX_FONT_COUNT] = {\n')
        for i in range(0, len(widths), 16):
            c.write('  ' + ', '.join('%d' % w for w in widths[i:i + 16]) + ',\n')
        c.write('};\n')
    print('wrote %s and %s' % (hpath, cpath))

    # ---- self-check: reconstruct each glyph via the exact emulator combine ----
    try:
        from PIL import Image
    except ImportError:
        return
    ng = count
    im = Image.new('RGB', (ng * (TILE_W + 1), TILE_H), (30, 30, 30))
    px = im.load()
    for gi in range(ng):
        base = gi * TILE_WORDS
        for y in range(TILE_H):
            w01_0 = pat0[base + y]; w23_0 = pat0[base + 8 + y]
            w01_1 = pat1[base + y]; w23_1 = pat1[base + 8 + y]
            for x in range(TILE_W):
                b = 7 - x
                hi = ((w01_0 >> b) & 1) | ((w01_0 >> (b + 8)) & 1) << 1 | \
                     ((w23_0 >> b) & 1) << 2 | ((w23_0 >> (b + 8)) & 1) << 3
                lo = ((w01_1 >> b) & 1) | ((w01_1 >> (b + 8)) & 1) << 1 | \
                     ((w23_1 >> b) & 1) << 2 | ((w23_1 >> (b + 8)) & 1) << 3
                if lo == 0:
                    continue
                idx = (hi << 4) | lo
                px[gi * (TILE_W + 1) + x, y] = pal[idx]
    out_png = os.path.join(os.path.dirname(args.out.rstrip('/')) or '.', 'assets', 'font_recon.png')
    os.makedirs(os.path.dirname(out_png), exist_ok=True)
    im.resize((im.size[0] * 4, im.size[1] * 4), Image.NEAREST).save(out_png)
    print('self-check: recon strip -> %s' % out_png)


if __name__ == '__main__':
    main()
