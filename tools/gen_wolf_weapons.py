#!/usr/bin/env python3
"""gen_wolf_weapons.py -- convert the ATARI JAGUAR Wolfenstein 3-D first-person
weapon artwork (assets/jaguar/weapons.png) into PC-FX HuC6270 VDC hardware
sprites in 256-COLOUR combined-VDC mode, matching platform/pcfx_weapon.c's exact
struct contract (src/generated/pcfx_weapons.h).

WHY JAGUAR ART (not the PC VSWAP compshapes): the Jaguar port re-drew the
weapons at a much higher fidelity (full 128px, shaded barrels, big muzzle
flames). This generator replaces the old VSWAP.WL6-sourced weapon sprites with
that Jaguar art, cut straight from the ripped sprite sheet.

SHEET LAYOUT (assets/jaguar/weapons.png, 769x516 RGBA):
    6 columns x 4 rows of 127x128 cells on a 1px grid.
      column pitch 128 (content x = col*128+1 .. col*128+127),
      row    pitch 129 (content y = row*129+1 .. row*129+128).
    columns:  0 knife  1 pistol  2 SMG(machinegun)  3 chaingun
              4 flamethrower  5 rocket  -- 4 and 5 are IGNORED (no Wolf3D
              shareware weapon uses them).
    rows are the 4 Jaguar animation poses: 0 ready, 1 raise, 2 fire, 3 recoil.
Transparency comes from the sheet's ALPHA CHANNEL when it has one, and falls
back to colour-keying the flat backdrop greys for an alpha-less rip -- see
extract_cell for why the two need different treatment.

FRAME MAPPING (Wolf4SDL DrawPlayerWeapon: weaponframe 0..4 = READY,ATK1..ATK4):
the engine animates 5 frames but the Jaguar sheet has 4 poses, so frame 4
(ATK4, the weapon settling back down) reuses pose 3.  frame -> jaguar row =
min(frame, 3).

256-COLOUR SPRITES combine BOTH HuC6270 VDCs (mednafen/king.c mixer contract):
    combined_index = (VDC0.pixel4bpp << 4) | VDC1.pixel4bpp     (chip0=high, chip1=low)
    the pixel is TRANSPARENT iff VDC1's low nibble is 0
    every OPAQUE colour must land in a palette slot whose LOW NIBBLE is
    non-zero (slot 0 is the sole transparent slot).
The weapon sprite reads the SAME shared VCE 0..255 palette as the KING scene
(pcfx_weapon.c), so each truecolour Jaguar pixel is quantised to the nearest
Wolf gamepal (wolfpal.inc) entry that satisfies the safe-slot rule -- that way
palette fades tint the weapon together with the world.

Usage: tools/gen_wolf_weapons.py --sheet assets/jaguar/weapons.png
                                  --wl6dir DIR [--out src/generated]
                                  [--png assets/weapons] [--wolf4sdl DIR]
"""
import argparse
import os
import struct
import sys
from collections import deque

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wolf_formats as wf
import lz4_block

CELL_W = 16
CELL_H = 64
CELL_WORDS = 256           # per VDC: 4 vblocks * 4 planes * 16 rows

# The Jaguar art is already full-size (128px tall), so -- unlike the old
# 2x-prescaled 64px VSWAP path -- it is cut into VDC sprite cells AS-IS.
# 128x128 = 8 cells wide x 2 cells tall of 16x64 each -> up to 16 cells/frame.
SPRITE_GRID = 128
NCOLS = SPRITE_GRID // CELL_W           # 8 cells wide
NROWS = SPRITE_GRID // CELL_H           # 2 cells tall

# Jaguar sheet geometry.
SHEET_CELL_W = 127
SHEET_CELL_H = 128
SHEET_COL_PITCH = 128
SHEET_ROW_PITCH = 129
# Flat backdrop / grid-border greys that mark transparency on the ripped sheet.
BACKDROP = {(125, 146, 158), (102, 119, 129), (99, 116, 125)}

# WEP_* enum, include/wolf_weapons.h -- paired with its Jaguar sheet column.
WEP_KNIFE, WEP_PISTOL, WEP_MACHINEGUN, WEP_CHAINGUN = range(4)
WEAPONS = [
    (WEP_KNIFE,      'KNIFE',      0),
    (WEP_PISTOL,     'PISTOL',     1),
    (WEP_MACHINEGUN, 'MACHINEGUN', 2),
    (WEP_CHAINGUN,   'CHAIN',      3),
]
FRAMES_PER_WEAPON = 5          # engine frames 0..4 (ATK4 reuses pose 3)
JAG_ROWS = 4


def safe_slots():
    return [s for s in range(1, 256) if (s & 0x0F) != 0]


def build_quantizer(pal):
    """RGB -> nearest safe gamepal index (low nibble != 0, never slot 0),
    memoised. Same perceptual weighting as the old build_palette_remap."""
    slots = safe_slots()
    cache = {}

    def q(rgb):
        v = cache.get(rgb)
        if v is not None:
            return v
        r, g, b = rgb
        best, bd = slots[0], 1 << 30
        for s in slots:
            cr, cg, cb = pal[s]
            dr, dg, db = cr - r, cg - g, cb - b
            d = 2 * dr * dr + 4 * dg * dg + db * db
            if d < bd:
                best, bd = s, d
        cache[rgb] = best
        return best
    return q, cache


def sheet_is_alpha_keyed(im):
    """True when the sheet carries a real alpha channel (any transparent
    pixel). See extract_cell for why that switches off the colour-key path."""
    if im.mode != 'RGBA':
        return False
    alpha = im.getchannel('A')
    return alpha.getextrema()[0] < 128


def extract_cell(px, col, row, alpha_keyed):
    """Cut one Jaguar weapon cell into a 128x128 indexed bitmap (row-major),
    -1 = transparent. The 127px-wide source is left-aligned in the 128px cell
    (rightmost column stays transparent).

    Two transparency sources, in priority order:

      alpha_keyed (sheet_is_alpha_keyed) -- the sheet's own alpha channel is
        authoritative and is used VERBATIM: transparent iff a < 128. Nothing
        else is consulted. This is the correct path for a properly cut-out
        sheet and it is what the current assets/jaguar/weapons.png is.

      otherwise -- the legacy path for the original rip, which had no alpha
        and marked transparency with the two flat backdrop greys plus the 1px
        grid border. Because weapon pixels can legitimately BE one of those
        greys, the key is flood-filled inward from the cell border rather than
        applied per-pixel, so an interior grey pixel is never punched out.

    Using the flood fill on an alpha-keyed sheet is actively WRONG, which is
    what this split fixes: a transparent region fully enclosed by artwork is
    unreachable from the border, so the fill leaves it opaque and its
    (0,0,0,0) pixels quantise to black. On the current sheet that filled the
    SMG's trigger-guard and receiver gaps (12px per pose) and a 30px hole in
    the chaingun's recoil pose with solid black. The per-pixel colour key is
    equally wrong here for the mirror-image reason -- it punches out the 9
    opaque artwork pixels that happen to match a backdrop grey."""
    x0 = col * SHEET_COL_PITCH + 1
    y0 = row * SHEET_ROW_PITCH + 1
    w, h = SHEET_CELL_W, SHEET_CELL_H

    if alpha_keyed:
        transp = [[px[x0 + x, y0 + y][3] < 128 for x in range(w)] for y in range(h)]
    else:
        def is_bg(x, y):
            r, g, b, a = px[x0 + x, y0 + y]
            return a < 128 or (r, g, b) in BACKDROP

        # Flood the backdrop from every border pixel.
        transp = [[False] * w for _ in range(h)]
        dq = deque()
        for x in range(w):
            for y in (0, h - 1):
                if is_bg(x, y) and not transp[y][x]:
                    transp[y][x] = True
                    dq.append((x, y))
        for y in range(h):
            for x in (0, w - 1):
                if is_bg(x, y) and not transp[y][x]:
                    transp[y][x] = True
                    dq.append((x, y))
        while dq:
            x, y = dq.popleft()
            for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                nx, ny = x + dx, y + dy
                if 0 <= nx < w and 0 <= ny < h and not transp[ny][nx] and is_bg(nx, ny):
                    transp[ny][nx] = True
                    dq.append((nx, ny))

    bmp = [[-1] * SPRITE_GRID for _ in range(SPRITE_GRID)]
    for y in range(h):
        for x in range(w):
            if transp[y][x]:
                continue
            r, g, b, a = px[x0 + x, y0 + y]
            bmp[y][x] = (r, g, b)      # truecolour; quantised in pass 2
    return bmp


def cell_patterns(bmp, cc, cr):
    """One 16x64 cell at cell-column cc, cell-row cr -> VDC0/VDC1 pattern words.
    4 vertical 16x16 blocks, each 4 bitplanes x 16 rows; plane word bit (15-x)
    is screen column x."""
    pat0 = [0] * CELL_WORDS
    pat1 = [0] * CELL_WORDS
    nonempty = False
    x0 = cc * CELL_W
    y0 = cr * CELL_H
    for b in range(4):
        for row in range(16):
            yy = y0 + b * 16 + row
            p0 = [0, 0, 0, 0]
            p1 = [0, 0, 0, 0]
            for x in range(16):
                v = bmp[yy][x0 + x]
                if v <= 0:
                    continue
                nonempty = True
                bit = 1 << (15 - x)
                hi = (v >> 4) & 0xF
                lo = v & 0xF
                for pl in range(4):
                    if hi & (1 << pl):
                        p0[pl] |= bit
                    if lo & (1 << pl):
                        p1[pl] |= bit
            base = b * 64 + row
            for pl in range(4):
                pat0[base + pl * 16] = p0[pl]
                pat1[base + pl * 16] = p1[pl]
    return pat0, pat1, nonempty


def words_to_lz4(words):
    raw = bytearray()
    for w in words:
        raw += struct.pack('<H', w)
    blk = lz4_block.compress(bytes(raw))
    return struct.pack('<H', len(blk)) + blk


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--sheet', default='assets/jaguar/weapons.png')
    ap.add_argument('--wl6dir', required=True)
    ap.add_argument('--out', default='src/generated')
    ap.add_argument('--png', default='assets/weapons')
    ap.add_argument('--wolf4sdl', default=None)
    args = ap.parse_args()

    from PIL import Image

    wolf4sdl = args.wolf4sdl or os.path.join(args.wl6dir, 'Wolf4SDL')
    if not os.path.isdir(wolf4sdl):
        wolf4sdl = os.path.join(os.path.dirname(os.path.abspath(args.wl6dir)), 'Wolf4SDL')
    pal = wf.read_gamepal(wolf4sdl)
    quant, qcache = build_quantizer(pal)

    sheet = Image.open(args.sheet).convert('RGBA')
    px = sheet.load()
    alpha_keyed = sheet_is_alpha_keyed(sheet)
    print('Jaguar weapon sheet: %s %dx%d (%s)'
          % (args.sheet, sheet.width, sheet.height,
             'alpha channel' if alpha_keyed else 'backdrop colour key + flood fill'))

    # Pass 1: cut each weapon's 4 poses out of the sheet (truecolour).
    poses = {}   # (name, jag_row) -> 128x128 truecolour bitmap
    for (spr, name, scol) in WEAPONS:
        for jr in range(JAG_ROWS):
            poses[(name, jr)] = extract_cell(px, scol, jr, alpha_keyed)
        print('  %-10s column %d: 4 poses cut' % (name, scol))

    # Expand to the engine's 5 frames per weapon (frame 4 reuses pose 3).
    frames = []
    for (spr, name, scol) in WEAPONS:
        for fi in range(FRAMES_PER_WEAPON):
            jr = min(fi, JAG_ROWS - 1)
            frames.append(dict(spr=spr, name=name, frame=fi, bmp=poses[(name, jr)]))

    # Pass 2: quantise + build cells + per-frame LZ4 pattern blocks.
    cells = []          # (col, row, in-frame word offset)
    frame_recs = []      # (spr, frame, ncells, cell_start, c0_off, c1_off)
    frame_raw = []        # (fp0, fp1) uncompressed words, for the self-check
    pat0c = bytearray()
    pat1c = bytearray()
    raw_words = 0
    for f in frames:
        bmp = [[0 if v == -1 else quant(v) for v in row] for row in f['bmp']]
        cell_start = len(cells)
        fp0 = []; fp1 = []
        for cr in range(NROWS):
            for cc in range(NCOLS):
                p0, p1, ne = cell_patterns(bmp, cc, cr)
                if not ne:
                    continue
                cells.append((cc, cr, len(fp0)))
                fp0.extend(p0); fp1.extend(p1)
        ncells = len(cells) - cell_start
        raw_words += len(fp0)
        frame_raw.append((fp0, fp1))
        c0_off = len(pat0c); pat0c += words_to_lz4(fp0)
        c1_off = len(pat1c); pat1c += words_to_lz4(fp1)
        frame_recs.append((f['spr'], f['frame'], ncells, cell_start, c0_off, c1_off))

    total_cells = len(cells)
    max_ncells = max((r[2] for r in frame_recs), default=1)
    raw_kb = raw_words * 2 * 2 / 1024
    comp_kb = (len(pat0c) + len(pat1c)) / 1024
    print('quantised palette: %d unique source colours' % len(qcache))
    print('total: %d frames, %d cells (max %d/frame), %d pattern words/VDC -> LZ4 %.1f KB (raw %.1f KB)'
          % (len(frame_recs), total_cells, max_ncells, raw_words, comp_kb, raw_kb))

    os.makedirs(args.out, exist_ok=True)
    hpath = os.path.join(args.out, 'pcfx_weapons.h')
    with open(hpath, 'w') as h:
        h.write('/* GENERATED by tools/gen_wolf_weapons.py -- do not edit. */\n')
        h.write('#ifndef PCFX_WEAPONS_H\n#define PCFX_WEAPONS_H\n\n')
        h.write('#include <pcfx/types.h>\n\n')
        h.write('#define PCFX_WEP_CELL_W     %d\n' % CELL_W)
        h.write('#define PCFX_WEP_CELL_H     %d\n' % CELL_H)
        h.write('#define PCFX_WEP_CELL_WORDS %d   /* 4 x 16x16 blocks x 4bpp = 256 words per plane */\n'
                % CELL_WORDS)
        h.write('#define PCFX_WEP_MAX_CELLS  %d\n\n' % max_ncells)
        h.write('typedef struct {\n'
                '    int spr;          /* WEP_* enum, include/wolf_weapons.h */\n'
                "    int frame;         /* 0-based animation frame */\n"
                "    int ncells;\n"
                "    int cell_start;    /* index into pcfx_weapon_cells[] */\n"
                "    int c0_off;         /* byte offset into pcfx_weapon_pat0c[] (LZ4 block) */\n"
                "    int c1_off;\n"
                "} pcfx_wep_frame_t;\n\n")
        h.write('typedef struct {\n'
                "    int col, row;      /* cell position within the frame, in PCFX_WEP_CELL_W/H units */\n"
                "    int pat_ofs;        /* word offset into the decoded per-frame scratch */\n"
                "} pcfx_wep_cell_t;\n\n")
        h.write('#define PCFX_WEP_NUM_FRAMES %d\n\n' % len(frame_recs))
        h.write('extern const pcfx_wep_frame_t pcfx_weapon_frames[PCFX_WEP_NUM_FRAMES];\n')
        h.write('extern const pcfx_wep_cell_t  pcfx_weapon_cells[%d];\n' % total_cells)
        h.write('extern const unsigned char    pcfx_weapon_pat0c[%d];\n' % len(pat0c))
        h.write('extern const unsigned char    pcfx_weapon_pat1c[%d];\n\n' % len(pat1c))
        h.write('#endif\n')

    cpath = os.path.join(args.out, 'pcfx_weapons.c')
    with open(cpath, 'w') as c:
        c.write('/* GENERATED by tools/gen_wolf_weapons.py -- do not edit. */\n')
        c.write('#include "wolf_weapons.h"\n#include "pcfx_weapons.h"\n\n')

        def emit_bytes(name, blob):
            c.write('const unsigned char %s[%d] = {\n' % (name, len(blob)))
            for i in range(0, len(blob), 16):
                c.write('  ' + ', '.join('0x%02x' % b for b in blob[i:i + 16]) + ',\n')
            c.write('};\n\n')
        emit_bytes('pcfx_weapon_pat0c', pat0c)
        emit_bytes('pcfx_weapon_pat1c', pat1c)

        c.write('const pcfx_wep_cell_t pcfx_weapon_cells[%d] = {\n' % total_cells)
        for (cc, cr, ofs) in cells:
            c.write('  { %d, %d, %d },\n' % (cc, cr, ofs))
        c.write('};\n\n')

        c.write('const pcfx_wep_frame_t pcfx_weapon_frames[PCFX_WEP_NUM_FRAMES] = {\n')
        for (spr, frame, nc, cs, c0, c1) in frame_recs:
            c.write('  { %d, %d, %d, %d, %d, %d },\n' % (spr, frame, nc, cs, c0, c1))
        c.write('};\n')
    print('wrote %s and %s' % (hpath, cpath))

    # ------------------------------------------------------- self-check ------
    os.makedirs(args.png, exist_ok=True)
    for fi, (rec, f) in enumerate(zip(frame_recs, frames)):
        spr, frame, nc, cs, c0, c1 = rec
        fp0, fp1 = frame_raw[fi]
        im = Image.new('RGBA', (SPRITE_GRID, SPRITE_GRID), (0, 0, 0, 0))
        ipx = im.load()
        for ci in range(cs, cs + nc):
            cc, cr, ofs = cells[ci]
            for b in range(4):
                for row in range(16):
                    yy = cr * CELL_H + b * 16 + row
                    base = ofs + b * 64 + row
                    w0 = [fp0[base + pl * 16] for pl in range(4)]
                    w1 = [fp1[base + pl * 16] for pl in range(4)]
                    for x in range(16):
                        hi = sum(((w0[pl] >> (15 - x)) & 1) << pl for pl in range(4))
                        lo = sum(((w1[pl] >> (15 - x)) & 1) << pl for pl in range(4))
                        if lo == 0:
                            continue
                        idx = (hi << 4) | lo
                        r, g, b2 = pal[idx]
                        ipx[cc * CELL_W + x, yy] = (r, g, b2, 255)
        im.save(os.path.join(args.png, '%s_%d_recon.png' % (f['name'], f['frame'])))
    print('self-check: recon PNGs in %s' % args.png)


if __name__ == '__main__':
    main()
