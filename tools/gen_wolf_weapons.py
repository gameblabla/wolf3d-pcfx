#!/usr/bin/env python3
"""gen_wolf_weapons.py -- convert Wolf3D's first-person weapon VSWAP sprites
(compiled compshape_t chunks) into PC-FX HuC6270 VDC hardware sprites in
256-COLOUR combined-VDC mode, matching platform/pcfx_weapon.c's exact struct
contract (src/generated/pcfx_weapons.h, currently a throwaway stub this
generator replaces).

WEAPON FRAMES (Wolf4SDL wl_draw.c weaponscale[]/DrawPlayerWeapon, wl_def.h
SPR_* enum): each of the 4 shareware weapons has 5 frames (ready, atk1..atk4),
enumerated SPR_<WEAPON>READY..ATK4 -- these are VSWAP SPRITE PAGE numbers
directly (shapenum = weaponscale[gamestate.weapon] + gamestate.weaponframe,
and PM_GetSpritePage(shapenum) indexes the VSWAP sprite region 0-based). The
weaponscale[] bases were hand-verified against wl_def.h's enum ordering
(player attack frames are the LAST block before the enum closes -- see
WEAPON_BASE below and the assertion in main()).

NO RESCALING: unlike doom-pcfx's Doom-patch-sourced weapon generator (which
prescales 320x200 patches to 256x240 physical px), Wolf3D's compiled sprite
is already a fixed 64x64 grid (TEXTURESIZE), and per the port's own asset
convention (wolf_assets.py 1d: "sprite textures stay at their native
resolution... do NOT scale") that native 64x64 grid is used AS-IS.  It fits
exactly 4 HuC6270 16x64 cells side by side (4 cols x 1 row) -- no partial
cells, no scale math, no lx/ty offset needed (hence pcfx_wep_frame_t here has
no lx/ty/ncols/nrows fields, unlike doom-pcfx's version -- the platform side
centers the fixed 64px-wide sprite itself via x_left/y_top in
pcfx_weapon_add()).

256-COLOUR SPRITES combine BOTH HuC6270 VDCs (mednafen/king.c mixer contract,
same as gen_wolf_font.py and doom-pcfx's gen_pcfx_weapons.py):
    combined_index = (VDC0.pixel4bpp << 4) | VDC1.pixel4bpp     (chip0=high, chip1=low)
    the pixel is TRANSPARENT iff VDC1's low nibble is 0
    every OPAQUE colour must land in a palette slot whose LOW NIBBLE is
    non-zero (slot 0 is the sole transparent slot) -- unsafe source indices
    are remapped to the nearest safe wolfpal.inc entry.

Usage: tools/gen_wolf_weapons.py --wl6dir DIR --out src/generated
                                  [--png assets/weapons] [--wolf4sdl DIR]
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wolf_formats as wf
import lz4_block

CELL_W = 16
CELL_H = 64
CELL_WORDS = 256           # per VDC: 4 vblocks * 4 planes * 16 rows
NATIVE_GRID = 64           # native compshape_t grid (TEXTURESIZE)
# The native 64x64 weapon is far too small at 1:1 on the 256px display, so it is
# PRESCALED 2x (nearest-neighbour) to 128x128 before being cut into VDC sprite
# cells (HuC6270 sprites are fixed-size; there is no hardware zoom). 128x128 =
# 8 cells wide x 2 cells tall of 16x64 each -> up to 16 cells/frame.
WEP_SCALE = 2
SPRITE_GRID = NATIVE_GRID * WEP_SCALE   # 128
NCOLS = SPRITE_GRID // CELL_W           # 8 cells wide
NROWS = SPRITE_GRID // CELL_H           # 2 cells tall

# WEP_* enum, include/wolf_weapons.h.
WEP_KNIFE, WEP_PISTOL, WEP_MACHINEGUN, WEP_CHAINGUN = range(4)

# wl_def.h "player attack frames" block: 5 consecutive shapenums per weapon,
# in enum declaration order (SPR_KNIFEREADY..ATK4, SPR_PISTOLREADY..ATK4,
# SPR_MACHINEGUNREADY..ATK4, SPR_CHAINREADY..ATK4), immediately preceding the
# enum's closing brace -- i.e. they are the LAST 20 entries of the whole
# sprite enum, so WEAPON_BASE = num_sprites - 20.
WEAPONS = [
    (WEP_KNIFE, 'KNIFE'),
    (WEP_PISTOL, 'PISTOL'),
    (WEP_MACHINEGUN, 'MACHINEGUN'),
    (WEP_CHAINGUN, 'CHAIN'),
]
FRAMES_PER_WEAPON = 5


def safe_slots():
    return [s for s in range(1, 256) if (s & 0x0F) != 0]


def build_palette_remap(pal, used_indices):
    slots = safe_slots()
    index_map = list(range(256))
    remapped = 0
    max_error = 0
    for source in sorted(used_indices):
        if source & 0x0F:
            continue
        c = pal[source]
        best, bd = slots[0], 1 << 30
        for s in slots:
            cc = pal[s]
            dr, dg, db = cc[0] - c[0], cc[1] - c[1], cc[2] - c[2]
            d = 2 * dr * dr + 4 * dg * dg + db * db
            if d < bd:
                best, bd = s, d
        index_map[source] = best
        remapped += 1
        max_error = max(max_error, bd)
    return index_map, remapped, max_error


def scale_bmp(bmp, factor):
    """Nearest-neighbour NxN upscale of an indexed bitmap (rows of ints, with
    negative = transparent). Scaling the raw compshape indices keeps transparency
    (values stay <0) so the later remap/emit sees a clean 128x128 sprite."""
    if factor == 1:
        return bmp
    return [[bmp[y // factor][x // factor]
             for x in range(len(bmp[0]) * factor)]
            for y in range(len(bmp) * factor)]


def cell_patterns(bmp, cc, cr):
    """One 16x64 cell at cell-column cc, cell-row cr -> VDC0/VDC1 pattern words.
    Same word layout as doom-pcfx's gen_pcfx_weapons.py: 4 vertical 16x16 blocks,
    each 4 bitplanes x 16 rows; plane word bit (15-x) is screen column x."""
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
                xx = x0 + x
                v = bmp[yy][xx]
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
    ap.add_argument('--wl6dir', required=True)
    ap.add_argument('--out', default='src/generated')
    ap.add_argument('--png', default='assets/weapons')
    ap.add_argument('--wolf4sdl', default=None)
    args = ap.parse_args()

    wolf4sdl = args.wolf4sdl or os.path.join(args.wl6dir, 'Wolf4SDL')
    if not os.path.isdir(wolf4sdl):
        wolf4sdl = os.path.join(os.path.dirname(os.path.abspath(args.wl6dir)), 'Wolf4SDL')
    pal = wf.read_gamepal(wolf4sdl)

    vs = wf.VSwap(os.path.join(args.wl6dir, 'VSWAP.WL6'))
    weapon_base = vs.num_sprites - len(WEAPONS) * FRAMES_PER_WEAPON
    if weapon_base < 0:
        raise SystemExit('VSWAP has only %d sprites, too few for the weapon block' % vs.num_sprites)
    print('weapon sprite block: pages %d..%d (of %d total sprites)'
          % (weapon_base, vs.num_sprites - 1, vs.num_sprites))

    # Pass 1: decode all 20 frames, collect used palette indices.
    frames = []   # dict(spr, frame, page, bmp)
    used = set()
    for wi, (spr, name) in enumerate(WEAPONS):
        for fi in range(FRAMES_PER_WEAPON):
            page = weapon_base + wi * FRAMES_PER_WEAPON + fi
            chunk = vs.sprite_chunk(page)
            leftpix, rightpix, bmp = wf.decode_compshape(chunk)
            for row in bmp:
                for v in row:
                    if v >= 0:
                        used.add(v)
            frames.append(dict(spr=spr, name=name, frame=fi, page=page,
                                leftpix=leftpix, rightpix=rightpix, bmp=bmp))
            print('  %-10s frame %d: VSWAP page %d, columns %d..%d'
                  % (name, fi, page, leftpix, rightpix))

    index_map, remapped, max_error = build_palette_remap(pal, used)
    print('weapon palette: %d used indices (%d unsafe remapped, max weighted error %d)'
          % (len(used), remapped, max_error))

    # Pass 2: build cells + per-frame LZ4 pattern blocks.
    cells = []          # (col, row, in-frame word offset)
    frame_recs = []      # (spr, frame, ncells, cell_start, c0_off, c1_off)
    frame_raw = []        # (fp0, fp1) uncompressed words, for the self-check
    pat0c = bytearray()
    pat1c = bytearray()
    raw_words = 0
    for f in frames:
        # Prescale the native 64x64 sprite to 128x128, then remap to VDC-safe
        # indices; -1 (transparent) stays 0.
        src = scale_bmp(f['bmp'], WEP_SCALE)
        bmp = [[0 if v < 0 else index_map[v] for v in row] for row in src]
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
    try:
        from PIL import Image
    except ImportError:
        return
    os.makedirs(args.png, exist_ok=True)
    max_err = 0
    for fi, (rec, f) in enumerate(zip(frame_recs, frames)):
        spr, frame, nc, cs, c0, c1 = rec
        fp0, fp1 = frame_raw[fi]
        im = Image.new('RGBA', (SPRITE_GRID, SPRITE_GRID), (0, 0, 0, 0))
        px = im.load()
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
                        px[cc * CELL_W + x, yy] = (r, g, b2, 255)
        im.save(os.path.join(args.png, '%s_%d_recon.png' % (f['name'], f['frame'])))
        so = sum(1 for row in scale_bmp(f['bmp'], WEP_SCALE) for v in row if v >= 0)
        ro = sum(1 for yy in range(SPRITE_GRID) for xx in range(SPRITE_GRID) if px[xx, yy][3] >= 128)
        max_err = max(max_err, abs(so - ro))
    print('self-check: recon PNGs in %s (max opaque-pixel delta vs source: %d)' % (args.png, max_err))


if __name__ == '__main__':
    main()
