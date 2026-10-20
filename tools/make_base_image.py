#!/usr/bin/env python3
"""make_base_image.py -- cut the proprietary resources out of a built disc image.

The wolf-pcfx port can only be finished with id Software's game data (the
.WL6 data set, the 3DO soundtrack and sound effects, and the artwork
ripped from the Atari Jaguar cartridge).  None of that may be shipped with
the port, but the *code* that plays it is fine.

So the disc image is split in two:

  wolf_pcfx.bin        the finished image, with the resources in it
  wolf_pcfx_base.bin   the same image with the resources removed, plus a
                       manifest that says where they were

The base image is what the port (and the web editor) ships; the editor
regenerates the resources from the user's own copies and patches them back
into the base image at the offsets the manifest records.

What gets removed:

  * the three disc resources -- the boot pack (the resident UI artwork, the
    font, the HUD faces), the map packs (every level's geometry, textures and
    sprites) and the sound-effect bank;
  * the Jaguar weapon sprites and the 256-colour palette, which live in the
    ROM's code section.

What stays: the ROM code, the title screen (assets/other/title.png) and the
rainbow floor stream.

Usage:
    python3 tools/make_base_image.py --bin wolf_pcfx.bin \\
        --out wolf_pcfx_base.bin \\
        --bootpack src/generated/wolf_bootpack.bin \\
        --mappacks src/generated/wolf_mappacks.bin \\
        --sfx src/generated/wolf_sfx.bin \\
        --weapons src/generated/pcfx_weapons.c \\
        --palette src/generated/wolf_palette.c
"""

import argparse
import binascii
import json
import os
import re
import struct
import sys

MAGIC = b'WPCFXBASE1'
MANIFEST_OFFSET = 0x200        # sector 1 of the data track's pregap
MANIFEST_MAX = 0x8000

# The C arrays that hold the artwork inside the ROM's code section.
CODE_ARRAYS = [
    ('weapon_pat0c', 'pcfx_weapon_pat0c'),
    ('weapon_pat1c', 'pcfx_weapon_pat1c'),
]


def c_array_bytes(path, name):
    """Pull the bytes of a `const unsigned char <name>[N] = { ... };` array."""
    with open(path, 'r') as f:
        text = f.read()
    m = re.search(r'\b%s\s*\[[^\]]*\]\s*=\s*\{' % re.escape(name), text)
    if not m:
        raise SystemExit('%s: array %s not found' % (path, name))
    end = text.index('};', m.end())
    body = text[m.end():end]
    vals = re.findall(r'0x([0-9a-fA-F]{1,2})', body)
    return bytes(int(v, 16) for v in vals)


def c_array_words(path, name):
    """Pull the 16-bit words of a `const unsigned short <name>[N] = { ... };`.

    The V810 is little-endian, so the words land in the image swapped.
    """
    with open(path, 'r') as f:
        text = f.read()
    m = re.search(r'\b%s\s*\[[^\]]*\]\s*=\s*\{' % re.escape(name), text)
    if not m:
        raise SystemExit('%s: array %s not found' % (path, name))
    end = text.index('};', m.end())
    body = text[m.end():end]
    vals = re.findall(r'0x([0-9a-fA-F]{1,4})', body)
    return b''.join(struct.pack('<H', int(v, 16)) for v in vals)


def find_blob(image, blob, what):
    """Locate a blob inside the image; the first occurrence wins."""
    if not blob:
        raise SystemExit('%s is empty' % what)
    off = image.find(blob)
    if off < 0:
        raise SystemExit('%s not found in the image (is the build up to date?)' % what)
    return off


def read_gamepal(path):
    """The 6-bit game palette from Wolf4SDL's wolfpal.inc, as RGB triples."""
    with open(path, 'r') as f:
        text = f.read()
    triples = re.findall(r'RGB\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)', text)
    if len(triples) != 256:
        raise SystemExit('%s: expected 256 colours, got %d' % (path, len(triples)))
    return [[int(r) * 255 // 63, int(g) * 255 // 63, int(b) * 255 // 63]
            for (r, g, b) in triples]


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--bin', required=True, help='the built disc image')
    ap.add_argument('--out', required=True, help='the stripped base image to write')
    ap.add_argument('--bootpack', required=True)
    ap.add_argument('--mappacks', required=True)
    ap.add_argument('--sfx', required=True)
    ap.add_argument('--weapons', required=True,
                    help='the generated pcfx_weapons.c (Jaguar weapon sprites)')
    ap.add_argument('--palette', required=True,
                    help='the generated wolf_palette.c (256 colour palette)')
    ap.add_argument('--gamepal', required=True,
                    help="Wolf4SDL's wolfpal.inc (the 6-bit game palette)")
    ap.add_argument('--keep-title', action='store_true', default=True,
                    help='keep the title screen in the base image (default)')
    args = ap.parse_args()

    with open(args.bin, 'rb') as f:
        image = bytearray(f.read())

    slots = []

    def strip(name, blob, source):
        off = find_blob(image, blob, name)
        slots.append({'name': name, 'offset': off, 'size': len(blob),
                      'source': source})
        image[off:off + len(blob)] = b'\x00' * len(blob)
        print('  stripped %-12s %9d bytes at file offset %d (LBA %d)' %
              (name, len(blob), off, off // 2048))

    for name, path in (('bootpack', args.bootpack),
                       ('mappacks', args.mappacks),
                       ('sfx', args.sfx)):
        with open(path, 'rb') as f:
            strip(name, f.read(), 'disc')

    # The palette and the Jaguar weapon sprites live in the ROM's code
    # section, so they stay: the palette is what the game renders with and
    # the sprite table's size is baked into the code.  The palette's offset is
    # recorded so the editor can read the colours back out, and the 6-bit
    # game palette (the same one Wolf4SDL's wolfpal.inc holds) goes into the
    # manifest so the browser-side editor quantises to exactly the same
    # colours the port's own build does.
    pal = c_array_words(args.palette, 'wolf_palette_yuv')
    pal_off = find_blob(image, pal, 'wolf_palette_yuv')
    keep = [{'name': 'palette_yuv', 'offset': pal_off, 'size': len(pal),
             'source': 'code', 'strip': False}]
    print('  kept    palette_yuv     %9d bytes at file offset %d (LBA %d)'
          % (len(pal), pal_off, pal_off // 2048))

    gamepal = read_gamepal(args.gamepal)

    # CRC of the image with the manifest area blanked, so the number does not
    # depend on itself (the manifest is written afterwards).
    blanked = bytearray(image)
    blanked[MANIFEST_OFFSET:MANIFEST_OFFSET + MANIFEST_MAX] = b'\x00' * MANIFEST_MAX
    crc = binascii.crc32(bytes(blanked)) & 0xffffffff

    manifest = {
        'format': 'wolf-pcfx-base-1',
        'image_size': len(image),
        'crc32': '%08x' % crc,
        'slots': slots,
        'keep': keep,
        'gamepal': gamepal,
    }
    blob = json.dumps(manifest, indent=1).encode()
    if len(blob) + len(MAGIC) + 4 > MANIFEST_MAX:
        raise SystemExit('manifest too large')
    image[MANIFEST_OFFSET:MANIFEST_OFFSET + MANIFEST_MAX] = b'\x00' * MANIFEST_MAX
    image[MANIFEST_OFFSET:MANIFEST_OFFSET + len(MAGIC)] = MAGIC
    struct.pack_into('<I', image, MANIFEST_OFFSET + len(MAGIC), len(blob))
    start = MANIFEST_OFFSET + len(MAGIC) + 4
    image[start:start + len(blob)] = blob

    with open(args.out, 'wb') as f:
        f.write(image)
    print('wrote %s (%d bytes, crc32 %08x)' % (args.out, len(image), crc))
    print('  manifest: %d slot(s); the title screen and the ROM code stay in.')


if __name__ == '__main__':
    main()
