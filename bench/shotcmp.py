#!/usr/bin/env python3
"""Compare two bench/shots.sh screenshot sets pixel by pixel.

usage: shotcmp.py DIR REF_LABEL NEW_LABEL

Reports differing pixel counts for the whole 256x240 image and, separately,
for the 3D view only (rows 0..207) -- the HUD's face animation is timed
independently of the renderer, so a few HUD pixels differing between two
builds is expected while any 3D-view difference is a real regression.

Movement screenshots are only comparable between builds when game speed is
frame-rate independent (it is -- see bench/README.md), and a faster build
presents more frames within the same field count, so identical fields are the
same simulated instant. A HIGHER-fps build can legitimately differ by
sub-frame phase; treat 3D-view differences here as "inspect", not automatic
failure, and use the static shot as the strict gate.
"""
import sys, zlib, struct

def readpng(path):
    d = open(path, 'rb').read()
    assert d[:8] == b'\x89PNG\r\n\x1a\n', path
    pos, idat, w, h, bpp = 8, b'', 0, 0, 4
    while pos < len(d):
        ln = struct.unpack('>I', d[pos:pos+4])[0]
        typ = d[pos+4:pos+8]
        body = d[pos+8:pos+8+ln]
        if typ == b'IHDR':
            w, h, depth, ctype = struct.unpack('>IIBB', body[:10])
            assert depth == 8, 'only 8-bit PNGs'
            bpp = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]
        elif typ == b'IDAT':
            idat += body
        pos += 12 + ln
    raw = zlib.decompress(idat)
    stride = w * bpp
    out, prev = bytearray(), bytearray(stride)
    p = 0
    for _ in range(h):
        f = raw[p]; p += 1
        line = bytearray(raw[p:p+stride]); p += stride
        if f == 1:
            for i in range(bpp, stride): line[i] = (line[i] + line[i-bpp]) & 255
        elif f == 2:
            for i in range(stride): line[i] = (line[i] + prev[i]) & 255
        elif f == 3:
            for i in range(stride):
                a = line[i-bpp] if i >= bpp else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 255
        elif f == 4:
            for i in range(stride):
                a = line[i-bpp] if i >= bpp else 0
                c = prev[i-bpp] if i >= bpp else 0
                b = prev[i]
                pa, pb, pc = abs(b-c), abs(a-c), abs(a+b-2*c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 255
        out += line
        prev = line
    return w, h, bpp, bytes(out)

d, ref, new = sys.argv[1], sys.argv[2], sys.argv[3]
rc = 0
for shot in ('static2000', 'mv1700', 'mv2600', 'mv3400', 'mv4200'):
    a = '%s/%s.%s.png' % (d, ref, shot)
    b = '%s/%s.%s.png' % (d, new, shot)
    try:
        w, h, bpp, pa = readpng(a)
        w2, h2, bpp2, pb = readpng(b)
    except FileNotFoundError as e:
        print('%-11s MISSING %s' % (shot, e.filename)); rc = 1; continue
    assert (w, h, bpp) == (w2, h2, bpp2)
    stride = w * bpp
    view = tot = 0
    for y in range(h):
        for x in range(w):
            o = y * stride + x * bpp
            if pa[o:o+bpp] != pb[o:o+bpp]:
                tot += 1
                if y < 208: view += 1
    print('%-11s 3D-view diff %6d px   whole-image diff %6d px' % (shot, view, tot))
    if view:
        rc = 1
sys.exit(rc)
