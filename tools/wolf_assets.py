#!/usr/bin/env python3
"""wolf_assets.py -- bake Wolf3D (WL6 shareware data) VSWAP/GAMEMAPS/VGAGRAPH
assets into the PC-FX wolf-pcfx boot pack + map packs, and emit the palette
YUV table. See wolf_formats.py for the format ports this relies on.

CLI: python3 wolf_assets.py --wl6dir DIR --bootpack OUT.bin --mappacks OUT.bin
                             --palette OUT.h

Output container format (both files, per the platform-layer spec):

  magic[4] = "WPAK" (mappacks) or "WBOO" (bootpack)
  uint32_t nmaps
  nmaps x {
    char     name[8]
    uint32_t nlumps
    uint32_t hdr_off        -- offset to this entry's lump header table
    uint32_t pay_off        -- offset to this entry's payload region
    uint32_t pay_bytes
  }
  per-entry lump header table, nlumps x {
    uint32_t kind           -- 0 MAPPLANE0 1 MAPPLANE1 2 WALLTEX 3 SPRITE
                                4 MAPDIM 5 PIC 6 FONTGLYPH 7 DIGITPIC/ICONPIC
    uint32_t vswap_page     -- original VSWAP chunk# for kind 2/3, else 0
    uint32_t payload_off    -- offset from the START of the PAYLOAD region
    uint32_t disc_len       -- bytes on disc (compressed if lz4)
    uint32_t raw_len        -- decompressed size
    uint32_t lz4            -- 1 = LZ4 block (lz4_block.py framing), 0 = raw
  }
  payload region: concatenated lump bytes.

Compression policy (mirrors doom-pcfx's reasoning):
  kind 2 WALLTEX      -- RAW.  Sampled every frame as the renderer's texture
                          source; paying a decode on first touch (like every
                          other lump) is fine, but re-decoding on every
                          texture-cache miss during gameplay is not, so we
                          skip LZ4 for this kind entirely (matches doom-pcfx's
                          reasoning for its wall/flat textures).
  kind 0,1,3           -- LZ4 (map planes, sprites: loaded once per level,
                          decode cost is a one-time level-load cost).
  kind 5 (title PIC)   -- RAW, so it can DMA CD->KRAM with no CPU blit
                          (doom-pcfx TITLEPIC precedent).
  kind 4 MAPDIM        -- RAW (8 bytes, compression is pointless).
  kind 6,7 (boot pics) -- LZ4 (small, repetitive index bitmaps/glyph masks;
                          decoded once at boot, so the CPU cost is a
                          non-issue and LZ4 shrinks the CD image).
"""
import argparse
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wolf_formats as wf
import lz4_block
import wolf_jag_hud

KIND_MAPPLANE0 = 0
KIND_MAPPLANE1 = 1
KIND_WALLTEX = 2
KIND_SPRITE = 3
KIND_MAPDIM = 4
KIND_PIC = 5
KIND_FONTGLYPH = 6
KIND_ICONPIC = 7
KIND_FULLPIC = 8

NUMCHUNKS = 149
NUMPICS = 132
STARTPICS = 3
STARTFONT = 1

# ---------------------------------------------------------------------------
# gfxv_wl6.h pic constants actually needed:
#   - TITLEPIC (87): the boot title screen.
#   - The HUD icon set StatusDrawPic/StatusDrawFace draw in wl_agent.c/wl_play.c
#     (WL6 build only -- the SOD-only GODMODEFACE/BJWAITING/BJOUCH pics aren't
#     in this enum and are behind #ifdef SPEAR in Wolf4SDL, so they're not
#     reachable from this data set):
#       KNIFEPIC..GATLINGGUNPIC   (91-94)  weapon icon, StatusDrawPic(..,KNIFEPIC+gamestate.weapon)
#       NOKEYPIC,GOLDKEYPIC,SILVERKEYPIC (95-97)
#       N_BLANKPIC,N_0PIC..N_9PIC (98-108) StatusDrawPic(..,N_0PIC+digit)
#       FACE1APIC..FACE8APIC (109-130)     StatusDrawFace(FACE1APIC+3*hpgroup+faceframe)
#       GOTGATLINGPIC (131), MUTANTBJPIC (132)
# ---------------------------------------------------------------------------
TITLEPIC = 87
ICON_PICS = list(range(91, 133))  # KNIFEPIC(91) .. MUTANTBJPIC(132), inclusive

# The "lump" pic set the between-levels screens draw with (gfxv_wl6.h): the
# breathing BJ portrait, the "BJ wins" portrait, and the big yellow 16x16
# alphabet/digit tiles that wl_inter.c's Write() composes every string out of.
# Without these baked, LevelCompleted()/Victory() ran but painted an EMPTY
# screen and then sat in their wait-for-a-keypress loop, which reads as a hang.
#
# Baked as KIND_FULLPIC, NOT KIND_ICONPIC: the ICONPIC path keeps only every
# other source column (id_ca.c's legacy fat-pixel halving, which the Jaguar HUD
# art defeats by pre-doubling its width), and pre-doubling these would double
# both the on-disc size and the decompress scratch for no gain. FULLPIC stores
# them 1:1 and id_ca.c decompresses straight into the resident icon arena.
LUMP_PICS = list(range(43, 86))   # L_GUYPIC(43) .. L_BJWINSPIC(85), inclusive

# The three big portraits are baked SMALLER than the DOS originals. They sit in
# a left-hand gutter whose width is set by where the text can start, and at 256
# instead of 320 that gutter has to give up 64px: at their native 104px the
# breathing-BJ pair pushed the first text column out to x=104, which left
# "completed!" (152px) ending exactly on the right screen edge. Scaled down,
# the text starts at x=88 and every line keeps a 16px right margin -- see the
# IX_* layout block in src/wl_inter.c, which places these. Nearest-neighbour,
# so no palette index is invented (scale_image).
LUMP_PIC_SCALE = {
    43: (72, 61),   # L_GUYPIC   104x88, aspect kept
    84: (72, 61),   # L_GUY2PIC  (the exhale frame -- must match L_GUYPIC)
    85: (72, 72),   # L_BJWINSPIC 88x88
}


def rgb_to_yuv(r, g, b):
    """Python mirror of doom-pcfx platform/i_system_pcfx.c's rgb_to_yuv --
    a closest-representable Y8U4V4 search seeded from the analytic inverse,
    refined in a +/-3 window, with a forbid-grey rule so low-chroma dark
    colours don't collapse to neutral grey. See doom-pcfx's pcfx-yuv-palette
    skill for the rationale; this must stay bit-for-bit the same formula."""
    y0 = (77 * r + 150 * g + 29 * b) >> 8
    u4c = 8 + (b - y0) // 32
    v4c = 8 + (r - y0) // 18
    u4lo, u4hi = max(0, u4c - 3), min(15, u4c + 3)
    v4lo, v4hi = max(0, v4c - 3), min(15, v4c + 3)

    mx = max(r, g, b)
    mn = min(r, g, b)
    forbid_grey = (mx - mn) >= 8

    best_err = 1 << 30
    best_y, best_u4, best_v4 = 1, 8, 8
    for u4 in range(u4lo, u4hi + 1):
        u = (u4 << 4) - 128
        for v4 in range(v4lo, v4hi + 1):
            if forbid_grey and u4 == 8 and v4 == 8:
                continue
            v = (v4 << 4) - 128
            ro = (1167 * v) // 1024
            go = (-404 * u - 594 * v) // 1024
            bo = (2081 * u - 1 * v) // 1024
            y = (2 * (r - ro) + 4 * (g - go) + (b - bo) + 3) // 7
            y = max(0, min(255, y))
            rr = max(0, min(255, y + ro))
            gg = max(0, min(255, y + go))
            bb = max(0, min(255, y + bo))
            dr, dg, db = rr - r, gg - g, bb - b
            err = 2 * dr * dr + 4 * dg * dg + db * db
            if err < best_err:
                best_err = err
                best_y, best_u4, best_v4 = y, u4, v4
    if best_y < 1:
        best_y = 1
    return (best_y << 8) | (best_u4 << 4) | best_v4


def build_vswap_layout_header(vs, out_dir):
    """Emit the VSWAP page-numbering split (sprite_start/num_sprites/etc.) as a
    tiny C header. id_pm.c's PM_GetPage on PC-FX has no live VSWAP.WL6 to read
    these from at runtime (no filesystem), but it still needs the SAME split
    the map-pack builder used below (e.g. DOORWALL = PMSpriteStart - 8) to
    correctly route an absolute page number to a wall-page or sprite-page
    lookup table, so the value is baked once here instead of guessed."""
    path = os.path.join(out_dir, 'wolf_vswap_layout.h')
    with open(path, 'w') as f:
        f.write('/* GENERATED by tools/wolf_assets.py -- do not edit. */\n')
        f.write('#ifndef WOLF_VSWAP_LAYOUT_H\n#define WOLF_VSWAP_LAYOUT_H\n\n')
        f.write('#define WOLF_VSWAP_CHUNKS_IN_FILE %uu\n' % vs.chunks_in_file)
        f.write('#define WOLF_VSWAP_SPRITE_START   %uu\n' % vs.sprite_start)
        f.write('#define WOLF_VSWAP_NUM_WALLS      %uu\n' % vs.num_walls)
        f.write('#define WOLF_VSWAP_NUM_SPRITES    %uu\n' % vs.num_sprites)
        f.write('\n#endif\n')
    print('wrote %s' % path)


def find_safe_black_twin(pal):
    """Closest opaque (non-zero-index) palette entry to pure black, by squared
    RGB distance. Wolf3D's palette has no exact (0,0,0) twin (unlike doom-pcfx's
    PLAYPAL index 247), so this picks the nearest -- see the index-0 remap
    comment on WALLTEX/SPRITE below for why an opaque stand-in is needed at
    all."""
    best_i, best_d = 1, None
    for i in range(1, len(pal)):
        r, g, b = pal[i]
        d = r * r + g * g + b * b
        if best_d is None or d < best_d:
            best_i, best_d = i, d
    return best_i


def build_palette_header(pal, out_path):
    yuv = [rgb_to_yuv(r, g, b) for (r, g, b) in pal]
    # Index 0 is the engine's transparency/sky key -- match doom-pcfx (Y=0).
    # Any wall/sprite texel that legitimately wants opaque black must NOT use
    # index 0 any more (see the WALLTEX/SPRITE index-0 remap in
    # build_mappacks) -- it gets remapped to find_safe_black_twin() instead,
    # same fix doom-pcfx applies to PLAYPAL art via --fix-index0.
    yuv[0] = 0x0088

    hpath = out_path
    cpath = os.path.splitext(out_path)[0] + '.c'
    base = os.path.basename(hpath)
    guard = re.sub(r'[^A-Z0-9_]', '_', base.upper())

    with open(hpath, 'w') as h:
        h.write('/* GENERATED by tools/wolf_assets.py -- do not edit. */\n')
        h.write('#ifndef %s\n#define %s\n\n' % (guard, guard))
        h.write('/* Wolf3D VGA palette (wolfpal.inc) converted to PC-FX Y8U4V4:\n')
        h.write(' * one uint16 per colour, packed (Y<<8)|(U4<<4)|V4, same layout\n')
        h.write(' * and rgb_to_yuv formula as doom-pcfx platform/i_system_pcfx.c.\n')
        h.write(' * Index 0 = transparent (Y=0), matching the sky/RAINBOW key. */\n')
        h.write('#define WOLF_PALETTE_COUNT 256\n\n')
        h.write('extern const unsigned short wolf_palette_yuv[WOLF_PALETTE_COUNT];\n\n')
        h.write('#endif\n')

    with open(cpath, 'w') as c:
        c.write('/* GENERATED by tools/wolf_assets.py -- do not edit. */\n')
        c.write('#include "%s"\n\n' % base)
        c.write('const unsigned short wolf_palette_yuv[WOLF_PALETTE_COUNT] = {\n')
        for i in range(0, 256, 8):
            c.write('  ' + ', '.join('0x%04x' % w for w in yuv[i:i + 8]) + ',\n')
        c.write('};\n')
    print('wrote %s and %s' % (hpath, cpath))
    return yuv


# ---------------------------------------------------------------------------
# Container builder
# ---------------------------------------------------------------------------

class Lump:
    __slots__ = ('kind', 'vswap_page', 'raw', 'lz4')

    def __init__(self, kind, raw, vswap_page=0, lz4=False):
        self.kind = kind
        self.vswap_page = vswap_page
        self.raw = raw
        self.lz4 = lz4


def encode_lump_payload(lump: Lump):
    if lump.lz4:
        block = lz4_block.compress(lump.raw)
        payload = struct.pack('<H', len(block)) + block
        return payload, len(payload), len(lump.raw), 1
    return lump.raw, len(lump.raw), len(lump.raw), 0


def build_container(magic: bytes, entries):
    """entries: list of (name_str, [Lump, ...]). Returns file bytes."""
    ENTRYDIR_SIZE = 8 + 4 + 4 + 4 + 4  # name[8] + nlumps + hdr_off + pay_off + pay_bytes
    LUMPHDR_SIZE = 4 * 6

    out = bytearray()
    out += magic
    out += struct.pack('<I', len(entries))
    dir_off = len(out)
    out += b'\x00' * (ENTRYDIR_SIZE * len(entries))

    dir_records = []
    for name, lumps in entries:
        hdr_off = len(out)
        # Encode all payloads first so we know offsets/sizes for the header table.
        encoded = [encode_lump_payload(l) for l in lumps]
        pay_off = hdr_off + LUMPHDR_SIZE * len(lumps)
        cursor = 0
        lump_hdr_bytes = bytearray()
        payload_bytes = bytearray()
        for lump, (payload, disc_len, raw_len, lz4flag) in zip(lumps, encoded):
            lump_hdr_bytes += struct.pack('<IIIIII', lump.kind, lump.vswap_page,
                                           cursor, disc_len, raw_len, lz4flag)
            payload_bytes += payload
            cursor += disc_len
        out += lump_hdr_bytes
        out += payload_bytes
        pay_bytes = len(payload_bytes)
        nm = name.encode('ascii')[:8]
        nm = nm + b'\x00' * (8 - len(nm))
        dir_records.append((nm, len(lumps), hdr_off, pay_off, pay_bytes))

    for i, (nm, nlumps, hdr_off, pay_off, pay_bytes) in enumerate(dir_records):
        struct.pack_into('<8sIIII', out, dir_off + i * ENTRYDIR_SIZE,
                          nm, nlumps, hdr_off, pay_off, pay_bytes)
    return bytes(out)


# ---------------------------------------------------------------------------
# Boot pack
# ---------------------------------------------------------------------------

def scale_image(w, h, pixels, out_w, out_h):
    """Nearest-neighbour resize of an indexed (1 byte/px) image."""
    try:
        from PIL import Image
        im = Image.new('L', (w, h))
        im.putdata(list(pixels))
        im = im.resize((out_w, out_h), Image.NEAREST)
        return bytes(im.getdata())
    except ImportError:
        out = bytearray(out_w * out_h)
        for y in range(out_h):
            sy = min(h - 1, y * h // out_h)
            for x in range(out_w):
                sx = min(w - 1, x * w // out_w)
                out[y * out_w + x] = pixels[sy * w + sx]
        return bytes(out)


def build_bootpack(wl6dir, vg, pt, out_path, pal=None, hud_png=None):
    lumps = []

    # Jaguar HUD art (assets/jaguar/HUD.png) overriding the PC face/digit pics
    # the in-game HUD draws (DrawHUD). Each entry is (stored_w, height,
    # indexed8 bytes); stored_w is pre-doubled for id_ca's /2 icon decimation.
    hud_ov = {}
    if pal is not None and hud_png and os.path.isfile(hud_png):
        q = wolf_jag_hud.make_gamepal_quantizer(pal)
        hud_ov = wolf_jag_hud.build_hud_overrides(hud_png, q)
        print('  Jaguar HUD overrides: %d pics from %s' % (len(hud_ov), hud_png))

    # kind 5: title screen, rescaled 320x200 -> 256x240 (aspect-distorting
    # stretch, matching doom-pcfx's TITLEPIC precedent), stored RAW so it can
    # DMA straight CD->KRAM.
    w, h, px = wf.get_pic(vg, pt, STARTPICS, TITLEPIC)
    tw, th = 256, 240
    scaled = scale_image(w, h, px, tw, th)
    title_payload = struct.pack('<HH', tw, th) + scaled
    lumps.append(Lump(KIND_PIC, title_payload))
    print('  boot PIC TITLEPIC: %dx%d -> %dx%d, %d bytes raw' % (w, h, tw, th, len(title_payload)))

    # Any other pic >320px wide gets scaled to 256 wide (generic safety net;
    # no-op for this WL6 shareware set, nothing else is that wide).
    for chunk in ICON_PICS:
        if chunk in hud_ov:
            # Jaguar art replaces the PC pic for this chunk.
            w, h, px = hud_ov[chunk]
        else:
            r = wf.get_pic(vg, pt, STARTPICS, chunk)
            if r is None:
                continue
            w, h, px = r
            if w > 320:
                nw = 256
                nh = max(1, round(h * 256 / w))
                px = scale_image(w, h, px, nw, nh)
                w, h = nw, nh
        payload = struct.pack('<HH', w, h) + bytes(px)
        lumps.append(Lump(KIND_ICONPIC, payload, vswap_page=chunk, lz4=True))
    print('  boot ICONPIC: %d pics (chunks %d..%d, %d Jaguar-overridden)'
          % (len(ICON_PICS), ICON_PICS[0], ICON_PICS[-1], len(hud_ov)))

    # kind 8: the between-levels lump pics, stored at full resolution.
    #
    # These are OPAQUE rectangles -- L_GUYPIC in particular is a BJ portrait
    # matted on a black surround, and the alphabet tiles are letters on a
    # VIEWCOLOR field -- so their index-0 pixels mean "black", not "see
    # through me". On PC-FX index 0 IS the KING colour key (see
    # build_palette_header), so leaving them alone punched the whole portrait
    # surround out and let the RAINBOW floor show through as a grey box.
    # Same fix, and the same stand-in index, as the WALLTEX/SPRITE bake below.
    safe_black = find_safe_black_twin(pal) if pal is not None else 0
    n_full = full_raw = n_zero = 0
    for chunk in LUMP_PICS:
        r = wf.get_pic(vg, pt, STARTPICS, chunk)
        if r is None:
            continue
        w, h, px = r
        if chunk in LUMP_PIC_SCALE:
            nw, nh = LUMP_PIC_SCALE[chunk]
            px = scale_image(w, h, px, nw, nh)
            w, h = nw, nh
        px = bytes(px)
        if safe_black and 0 in px:
            n_zero += px.count(0)
            px = px.replace(b'\x00', bytes([safe_black]))
        payload = struct.pack('<HH', w, h) + bytes(px)
        lumps.append(Lump(KIND_FULLPIC, payload, vswap_page=chunk, lz4=True))
        n_full += 1
        full_raw += len(payload)
    print('  boot FULLPIC: %d pics (chunks %d..%d), %d bytes raw, %d index-0 '
          'pixels remapped to %d -> id_ca.c s_bootIconArena must hold that '
          'plus the ICONPIC set'
          % (n_full, LUMP_PICS[0], LUMP_PICS[-1], full_raw, n_zero, safe_black))

    # kind 6: font glyphs -- BOTH proportional fonts (STARTFONT+0 = small
    # font, STARTFONT+1 = bold menu-item font; wl_menu.c/wl_text.c/wl_inter.c
    # switch fontnumber between the two, see gfxv_wl6.h NUMFONT=2). vswap_page
    # packs (fontnum<<8)|charcode so id_ca.c's loader can route each glyph
    # lump back to its own reconstructed grsegs[STARTFONT+fontnum] fontstruct.
    NUMFONT = 2
    for fontnum in range(NUMFONT):
        font_raw = vg.chunk(STARTFONT + fontnum)
        font = wf.WolfFont(font_raw)
        nglyphs = 0
        for ch in range(256):
            gw, gh, rows = font.glyph_bitmap(ch)
            if gw <= 0:
                continue
            bmp = bytearray(gw * gh)
            for y, row in enumerate(rows):
                for x in range(gw):
                    bmp[y * gw + x] = 1 if row[x] else 0
            payload = struct.pack('<HH', gw, gh) + bytes(bmp)
            lumps.append(Lump(KIND_FONTGLYPH, payload, vswap_page=(fontnum << 8) | ch, lz4=True))
            nglyphs += 1
        print('  boot FONTGLYPH: font %d, %d glyphs, height %d' % (fontnum, nglyphs, font.height))

    data = build_container(b'WBOO', [('BOOT', lumps)])
    with open(out_path, 'wb') as f:
        f.write(data)
    return data, lumps


# ---------------------------------------------------------------------------
# Map packs
# ---------------------------------------------------------------------------

def map_slot_name(i):
    ep, n = divmod(i, 10)
    ep += 1
    if n < 8:
        return 'E%dM%d' % (ep, n + 1)
    return 'E%d%s' % (ep, 'B' if n == 8 else 'S')   # 8=Boss, 9=Secret


# --- index-0 remap (WALLTEX/SPRITE) ------------------------------------------
# The PC-FX renderer punches a see-through hole to the RAINBOW floor/ceiling
# layer wherever a KING BG0 pixel is left at palette index 0 (ScalePost's
# transparent seek fill -- see wl_draw.c). Wolf3D's own art, however, uses
# index 0 as an ordinary opaque colour (pure black in wolfpal.inc), so any
# wall texture or sprite texel that is genuinely black would otherwise render
# as a hole with the rainbow floor bleeding through it. Fix belongs in the
# converter (mirrors doom-pcfx's tools/bake_wad.py --fix-index0): rewrite every
# opaque index-0 texel to the closest non-zero palette entry
# (find_safe_black_twin) before baking, so the pixel still looks black but is
# opaque. Column/post transparency itself (SPRITE's compshape_t gaps) is
# unaffected -- only opaque pixel bytes inside posts are touched.

def remap_walltex_zero(chunk, safe):
    """WALLTEX chunks are a flat 64x64 (4096-byte) indexed bitmap, no header --
    every byte is a pixel, so a straight byte-wise replace is safe."""
    if 0 not in chunk:
        return chunk, 0
    buf = bytearray(chunk)
    n = buf.count(0)
    for i in range(len(buf)):
        if buf[i] == 0:
            buf[i] = safe
    return bytes(buf), n


def remap_sprite_zero(chunk, safe):
    """SPRITE chunks are compshape_t (see wolf_formats.decode_compshape):
    header + per-column post lists + pixel bytes, all interleaved in one
    blob. Only the actual opaque pixel bytes (chunk[top+y]) may be touched --
    blindly byte-scanning the whole chunk would corrupt the u16 offsets/
    counts in the post-list structure. Walks the same layout decode_compshape
    parses, patching pixel bytes in place instead of building a bitmap."""
    if len(chunk) < 4 + 64 * 2:
        return chunk, 0
    leftpix, rightpix = struct.unpack_from('<hh', chunk, 0)
    dataofs = struct.unpack_from('<64H', chunk, 4)
    buf = bytearray(chunk)
    n = 0
    for x in range(leftpix, rightpix + 1):
        p = dataofs[x - leftpix]
        while True:
            end = struct.unpack_from('<h', buf, p)[0] >> 1
            if end == 0:
                break
            top = struct.unpack_from('<h', buf, p + 2)[0]
            start = struct.unpack_from('<h', buf, p + 4)[0] >> 1
            for y in range(start, end):
                if buf[top + y] == 0:
                    buf[top + y] = safe
                    n += 1
            p += 6
    return bytes(buf), n


def wall_pages_for_plane0(plane0):
    pages = set()
    has_door = False
    for v in plane0:
        if 1 <= v <= 63:
            pages.add((v - 1) * 2)
            pages.add((v - 1) * 2 + 1)
        elif 90 <= v <= 101:
            has_door = True
    return pages, has_door


def build_mappacks(vs: wf.VSwap, maps, out_path, safe_black=None):
    entries = []
    summary = []
    doorwall = vs.sprite_start - 8
    remap_texels = [0]  # mutable counter closed over below

    def wall_chunk(page):
        c = vs.wall_chunk(page)
        if safe_black is None:
            return c
        c, n = remap_walltex_zero(c, safe_black)
        remap_texels[0] += n
        return c

    def sprite_chunk(page):
        c = vs.sprite_chunk(page)
        if safe_black is None or not c:
            return c
        c, n = remap_sprite_zero(c, safe_black)
        remap_texels[0] += n
        return c

    for i, hdr, plane0, plane1 in maps:
        lumps = []
        lumps.append(Lump(KIND_MAPDIM, struct.pack('<HH', hdr.width, hdr.height)))
        p0_bytes = struct.pack('<%dH' % len(plane0), *plane0)
        p1_bytes = struct.pack('<%dH' % len(plane1), *plane1)
        lumps.append(Lump(KIND_MAPPLANE0, p0_bytes, lz4=True))
        lumps.append(Lump(KIND_MAPPLANE1, p1_bytes, lz4=True))

        wall_pages, has_door = wall_pages_for_plane0(plane0)
        if has_door:
            # DOORWALL..DOORWALL+7 (id_pm.h's DOORWALL = PMSpriteStart-8):
            # 8 consecutive VSWAP wall pages cover every door texture
            # variant wl_draw.c's door-rendering path can select (locked/
            # unlocked, vertical/horizontal, elevator -- see its DOORWALL+N
            # call sites), not just the base DOORWALL page. Baking only the
            # base page left the other 7 unresident, so PM_GetPage crashed
            # (Quit "wall page N not loaded") on any level with a locked or
            # elevator door needing one of the higher variants.
            for n in range(8):
                wall_pages.add(doorwall + n)
        wall_pages = sorted(p for p in wall_pages if 0 <= p < vs.num_walls)
        for page in wall_pages:
            lumps.append(Lump(KIND_WALLTEX, wall_chunk(page), vswap_page=page, lz4=False))

        # Sprite dead-code elimination by exact plane1 object-code needs the
        # full actor/state class table (per-actor multi-frame shapenum lists
        # in wl_act1.c/wl_state.c); porting that is out of scope for a first
        # pass, so -- as the spec explicitly allows -- every level ships the
        # WHOLE VSWAP sprite set (436 chunks/level) rather than guessing a
        # wrong subset. This inflates mappacks.bin (see report) but is
        # correct-by-construction.
        for page in range(vs.num_sprites):
            lumps.append(Lump(KIND_SPRITE, sprite_chunk(page), vswap_page=page, lz4=True))

        name = map_slot_name(i)
        entries.append((name, lumps))

        disc_total = sum(encode_lump_payload(l)[1] for l in lumps)
        raw_total = sum(len(l.raw) for l in lumps)
        summary.append((name, len(wall_pages), vs.num_sprites, raw_total, disc_total))

    data = build_container(b'WPAK', entries)
    with open(out_path, 'wb') as f:
        f.write(data)
    if safe_black is not None:
        print('  index-0 remap: %d opaque black texels -> palette index %d'
              % (remap_texels[0], safe_black))
    return data, summary


# ---------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--wl6dir', required=True)
    ap.add_argument('--bootpack', required=True)
    ap.add_argument('--mappacks', required=True)
    ap.add_argument('--palette', required=True)
    ap.add_argument('--wolf4sdl', default=None,
                     help='Wolf4SDL reference source dir (for wolfpal.inc); '
                          'defaults to ../Wolf4SDL next to --wl6dir')
    ap.add_argument('--hud-png', default='assets/jaguar/HUD.png',
                     help='Atari Jaguar HUD sheet; overrides the PC face/digit '
                          'pics with Jaguar art when present')
    args = ap.parse_args()

    wl6dir = args.wl6dir
    wolf4sdl = args.wolf4sdl or os.path.join(wl6dir, 'Wolf4SDL')
    if not os.path.isdir(wolf4sdl):
        wolf4sdl = os.path.join(os.path.dirname(os.path.abspath(wl6dir)), 'Wolf4SDL')

    print('== palette ==')
    pal = wf.read_gamepal(wolf4sdl)
    os.makedirs(os.path.dirname(os.path.abspath(args.palette)) or '.', exist_ok=True)
    build_palette_header(pal, args.palette)
    safe_black = find_safe_black_twin(pal)
    print('  index-0 (transparent key) opaque-black stand-in: index %d %r'
          % (safe_black, pal[safe_black]))

    print('== VSWAP ==')
    vs = wf.VSwap(os.path.join(wl6dir, 'VSWAP.WL6'))
    print('  %d chunks: %d walls, %d sprites, %d sounds (skipped)'
          % (vs.chunks_in_file, vs.num_walls, vs.num_sprites,
             vs.chunks_in_file - vs.sound_start))
    build_vswap_layout_header(vs, os.path.dirname(os.path.abspath(args.mappacks)) or '.')

    print('== VGAGRAPH ==')
    vg = wf.VgaGraph(os.path.join(wl6dir, 'VGAHEAD.WL6'), os.path.join(wl6dir, 'VGADICT.WL6'),
                      os.path.join(wl6dir, 'VGAGRAPH.WL6'), NUMCHUNKS)
    pt = wf.PicTable(vg, NUMPICS)

    print('== GAMEMAPS ==')
    maps = wf.load_maps(os.path.join(wl6dir, 'MAPHEAD.WL6'), os.path.join(wl6dir, 'GAMEMAPS.WL6'))
    print('  %d populated levels' % len(maps))

    print('== boot pack ==')
    os.makedirs(os.path.dirname(os.path.abspath(args.bootpack)) or '.', exist_ok=True)
    boot_data, boot_lumps = build_bootpack(wl6dir, vg, pt, args.bootpack,
                                            pal=pal, hud_png=args.hud_png)
    print('  wrote %s (%d bytes)' % (args.bootpack, len(boot_data)))

    print('== map packs ==')
    os.makedirs(os.path.dirname(os.path.abspath(args.mappacks)) or '.', exist_ok=True)
    map_data, summary = build_mappacks(vs, maps, args.mappacks, safe_black=safe_black)
    print('  wrote %s (%d bytes)' % (args.mappacks, len(map_data)))

    print()
    print('%-8s %10s %10s %14s %14s' % ('level', 'wallpages', 'sprites', 'raw bytes', 'disc bytes'))
    for name, nwalls, nsprites, raw_total, disc_total in summary:
        print('%-8s %10d %10d %14d %14d' % (name, nwalls, nsprites, raw_total, disc_total))
    total_raw = sum(s[3] for s in summary)
    total_disc = sum(s[4] for s in summary)
    print('%-8s %10s %10s %14d %14d' % ('TOTAL', '', '', total_raw, total_disc))


if __name__ == '__main__':
    main()
