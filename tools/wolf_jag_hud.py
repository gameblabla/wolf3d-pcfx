#!/usr/bin/env python3
"""wolf_jag_hud.py -- lift the in-game HUD artwork (BJ faces, status digits,
ammo icon) out of the ATARI JAGUAR Wolfenstein 3-D HUD sheet
(assets/jaguar/HUD.png) and hand it to the boot-pack builder (wolf_assets.py)
as indexed-8bpp ICONPIC lumps, quantised to the Wolf gamepal.

These OVERRIDE the corresponding PC (VGAGRAPH) pics so the running game draws
the Jaguar face/number art instead. Only the pics the PC-FX HUD actually renders
are replaced -- the animated BJ face and the ammo-counter digits (DrawHUD in
src/wl_agent.c). Keys / weapon-icon pics are left as their PC originals (this
port never draws them: StatusDrawPic is a no-op).

SHEET LAYOUT (assets/jaguar/HUD.png, 199x376 RGBA, two flat backdrop greys):
  - BJ face grid, 5 columns of look-variants x health rows:
        rows 0..5  y = 77,110,143,176,209,242 (+31)   5 faces each
        row  6     y = 275                            3 faces (near-death)
        row  7     y = 308                            2 faces (grin, dead)
    column x-bands: 1..25, 30..60, 65..94, 99..124, 134..157.
    The engine's HUD_FacePic() picks FACE1APIC + 3*health_group + faceframe
    with health_group 0..6 (7 rows of 3 idle frames) plus the dead / special
    faces, so rows 0..6 columns 0..2 feed FACE1A..FACE7C, and row 7 feeds the
    dead face (FACE8APIC) / grin (GOTGATLINGPIC) / mutant (MUTANTBJPIC).
  - status digits 0..9 along the bottom:
        0..4 at y 341..360, 5..9 at y 360..376 (x-bands below).

id_ca.c's ICONPIC loader stores every OTHER source column (hw = w/2, pix[x*2])
-- a legacy fat-pixel halving. To land the art at full resolution we emit each
bitmap at DOUBLE width (every column duplicated); the loader's decimation then
reproduces the intended pixels exactly.

Transparency: index 0 (the KING/RAINBOW colour key, Y=0 in wolf_palette); the
artwork is quantised into indices 1..255. WHICH source pixels are transparent
comes from the sheet's ALPHA CHANNEL when it has one, and otherwise from
colour-keying the flat backdrop greys -- see _set_transparency_source.
"""
import os
from collections import deque

# gfxv_wl6.h chunk numbers.
STARTPICS = 3
N_BLANKPIC = 98
N_0PIC = 99
FACE1APIC = 109
FACE8APIC = 130
GOTGATLINGPIC = 131
MUTANTBJPIC = 132
GUNPIC = 92                 # weapon-icon pic (never drawn by this port) -> ammo bullet

BACKDROP = {(125, 146, 158), (102, 119, 129), (99, 116, 125)}

# Top-left ammo bullet/cartridge icon (a thin 7x16 cartridge), scaled ~1.6x to
# sit beside the ammo count in the 32px VDC HUD tile strip, aspect preserved.
AMMO_ICON_BOX = (9, 10, 16, 26)     # tight source bbox (x0,y0,x1,y1) = 7x16
AMMO_ICON_W, AMMO_ICON_H = 11, 26   # display size (7:16 aspect kept)

FACE_ROWS = [(77, 108), (110, 141), (143, 174), (176, 207),
             (209, 240), (242, 273), (275, 306), (308, 339)]
FACE_COLS = [(1, 25), (30, 60), (65, 94), (99, 124), (134, 157)]
FACE_W, FACE_H = 24, 32     # display size (per-frame consistent canvas)

# The two digit rows nearly touch: row-A (0-4) glyphs span y342..357, a blank
# line sits at y358, row-B (5-9) glyphs span y359..374. The old (341,360)/
# (360,376) split let row A's bbox reach into y359 -- catching the top sliver of
# the digit below (the stray underline seen beneath the "3") -- and clipped
# row B's top pixel row. Cut cleanly at the y358 gap instead.
DIGIT_ROW_A = (341, 358)    # 0..4
DIGIT_ROW_B = (358, 376)    # 5..9
DIGIT_COLS_A = [(30, 46), (48, 62), (64, 79), (80, 95), (98, 114)]
DIGIT_COLS_B = [(29, 45), (47, 63), (64, 79), (81, 97), (98, 114)]
DIGIT_W, DIGIT_H = 16, 18   # display size


# Set by _set_transparency_source() from the sheet actually loaded.
_ALPHA_KEYED = False


def _set_transparency_source(im):
    """Decide how this sheet marks transparency, and say so.

    A sheet with a real alpha channel is taken at its word: transparent iff
    a < 128, and the BACKDROP colour key is NOT consulted. That matters
    because the greys in BACKDROP are ordinary colours that also occur inside
    the artwork -- on the current cut-out assets/jaguar/HUD.png, 19 opaque
    pixels match one, and colour-keying them punches pinholes through the face
    art. The colour key only exists for the original alpha-less rip, where the
    flat backdrop was the only transparency signal available."""
    global _ALPHA_KEYED
    _ALPHA_KEYED = im.mode == 'RGBA' and im.getchannel('A').getextrema()[0] < 128
    return _ALPHA_KEYED


def _is_bg(px, x, y):
    p = px[x, y]
    if _ALPHA_KEYED:
        return p[3] < 128
    return p[3] < 128 or (p[0], p[1], p[2]) in BACKDROP


def _bbox(px, x0, x1, y0, y1):
    minx = miny = 1 << 30
    maxx = maxy = -1
    for y in range(y0, y1):
        for x in range(x0, x1):
            if not _is_bg(px, x, y):
                if x < minx: minx = x
                if x > maxx: maxx = x
                if y < miny: miny = y
                if y > maxy: maxy = y
    if maxx < 0:
        return None
    return minx, miny, maxx + 1, maxy + 1


def _extract_indexed(px, box, canvas_w, canvas_h, quant, valign='center'):
    """Cut the artwork in `box`, quantise, and centre it in a canvas_w x
    canvas_h indexed bitmap (index 0 = transparent), then DOUBLE the width for
    id_ca's /2 decimation. Returns (2*canvas_w, canvas_h, bytes)."""
    x0, y0, x1, y1 = box
    bw, bh = x1 - x0, y1 - y0
    # clamp to canvas, centre
    ox = (canvas_w - bw) // 2
    if valign == 'bottom':
        oy = canvas_h - bh
    else:
        oy = (canvas_h - bh) // 2
    idx = bytearray(canvas_w * canvas_h)   # 0 = transparent
    for y in range(bh):
        cy = oy + y
        if cy < 0 or cy >= canvas_h:
            continue
        for x in range(bw):
            cx = ox + x
            if cx < 0 or cx >= canvas_w:
                continue
            sx, sy = x0 + x, y0 + y
            if _is_bg(px, sx, sy):
                continue
            p = px[sx, sy]
            idx[cy * canvas_w + cx] = quant((p[0], p[1], p[2]))
    # column-double
    dw = canvas_w * 2
    out = bytearray(dw * canvas_h)
    for y in range(canvas_h):
        for x in range(canvas_w):
            v = idx[y * canvas_w + x]
            out[y * dw + x * 2] = v
            out[y * dw + x * 2 + 1] = v
    return dw, canvas_h, bytes(out)


def build_hud_overrides(hud_png_path, quant):
    """Return {chunk_number: (stored_w, height, indexed_bytes)} overriding the
    PC HUD pics with Jaguar art. `quant(rgb)->index` maps a truecolour pixel to
    a gamepal index in 1..255 (never 0)."""
    from PIL import Image
    im = Image.open(hud_png_path).convert('RGBA')
    _set_transparency_source(im)
    px = im.load()
    ov = {}

    # ---- faces: rows 0..6 cols 0..2 -> FACE1A..FACE7C ----
    for group in range(7):
        y0, y1 = FACE_ROWS[group]
        for frame in range(3):
            x0, x1 = FACE_COLS[frame]
            bb = _bbox(px, x0, x1, y0, y1)
            if not bb:
                continue
            chunk = FACE1APIC + 3 * group + frame
            ov[chunk] = _extract_indexed(px, bb, FACE_W, FACE_H, quant, 'bottom')

    # ---- special faces from row 7 (grin, dead) ----
    y0, y1 = FACE_ROWS[7]
    grin = _bbox(px, *FACE_COLS[0], y0, y1)
    dead = _bbox(px, *FACE_COLS[1], y0, y1)
    if grin:
        ov[GOTGATLINGPIC] = _extract_indexed(px, grin, FACE_W, FACE_H, quant, 'bottom')
    if dead:
        cell = _extract_indexed(px, dead, FACE_W, FACE_H, quant, 'bottom')
        ov[FACE8APIC] = cell
        ov[MUTANTBJPIC] = cell

    # ---- digits 0..9 ----
    for i, (x0, x1) in enumerate(DIGIT_COLS_A):
        bb = _bbox(px, x0, x1, *DIGIT_ROW_A)
        if bb:
            ov[N_0PIC + i] = _extract_indexed(px, bb, DIGIT_W, DIGIT_H, quant)
    for i, (x0, x1) in enumerate(DIGIT_COLS_B):
        bb = _bbox(px, x0, x1, *DIGIT_ROW_B)
        if bb:
            ov[N_0PIC + 5 + i] = _extract_indexed(px, bb, DIGIT_W, DIGIT_H, quant)

    # N_BLANKPIC -> fully transparent (index 0), same stored geometry as a digit.
    ov[N_BLANKPIC] = (DIGIT_W * 2, DIGIT_H, bytes(DIGIT_W * 2 * DIGIT_H))

    # ---- ammo bullet icon (repurposes the never-drawn GUNPIC chunk) ----
    x0, y0, x1, y1 = AMMO_ICON_BOX
    crop = im.crop((x0, y0, x1, y1)).resize((AMMO_ICON_W, AMMO_ICON_H), Image.LANCZOS)
    cp = crop.load()
    cw, ch = AMMO_ICON_W, AMMO_ICON_H
    idx = bytearray(cw * ch)
    for y in range(ch):
        for x in range(cw):
            r, g, b, a = cp[x, y]
            if a < 128 or (not _ALPHA_KEYED and (r, g, b) in BACKDROP):
                continue
            idx[y * cw + x] = quant((r, g, b))
    dw = cw * 2
    doubled = bytearray(dw * ch)
    for y in range(ch):
        for x in range(cw):
            v = idx[y * cw + x]
            doubled[y * dw + x * 2] = v
            doubled[y * dw + x * 2 + 1] = v
    ov[GUNPIC] = (dw, ch, bytes(doubled))

    return ov


def make_gamepal_quantizer(pal):
    """RGB -> nearest gamepal index whose BOTH VDC nibbles are non-zero
    ((i & 0x0F) and (i & 0xF0)). The HUD art becomes VDC BG tiles composited
    over the KING scene AND the weapon sprites (platform/pcfx_text.c): a tile
    pixel is transparent where its low nibble is 0, and it only hides the weapon
    (drawn behind the BG) on BOTH VDCs where its high nibble is also non-zero.
    So every opaque HUD colour must have both nibbles set; index 0 stays the
    sole transparent slot. 225 of 256 slots qualify -- ample for flesh/steel/
    blood tones."""
    cache = {}
    slots = [s for s in range(1, 256) if (s & 0x0F) and (s & 0xF0)]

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
    return q
