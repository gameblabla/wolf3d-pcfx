"""wolf_formats.py -- host-side parsers for id Software's Wolfenstein 3D
shareware (WL6) data formats: VSWAP (walls/sprites/sounds), GAMEMAPS/MAPHEAD
(RLEW+Carmack compressed maps), VGAGRAPH/VGAHEAD/VGADICT (Huffman-compressed,
EGA-planar pics + proportional font).

Every routine here is a line-for-line port of the corresponding C function in
Wolf4SDL (id_ca.c / id_pm.c / id_vl.c / id_vh.c) -- see the comments pointing
at the source function each one mirrors. Do not "clean up" the bit-fiddling;
it must match the on-disk format exactly, including its historical quirks
(the NEARTAG/FARTAG word-oriented Carmack codec, the 3-byte packed VGAHEAD
offsets, the EGA 4-plane pic interleave).
"""
import struct

# ---------------------------------------------------------------------------
# CAL_HuffExpand (id_ca.c) -- 254-node binary Huffman decoder. hufftable is a
# list of 255 (bit0, bit1) pairs; node 254 is always the head node. A node
# value < 256 is a literal byte, otherwise it's 256+node-index of the next
# internal node.
# ---------------------------------------------------------------------------

def parse_huffman_table(raw: bytes):
    table = []
    for i in range(255):
        bit0, bit1 = struct.unpack_from('<HH', raw, i * 4)
        table.append((bit0, bit1))
    return table


def huff_expand(src: bytes, length: int, hufftable) -> bytes:
    if length == 0:
        return b''
    dest = bytearray()
    head = 254
    node = head
    pos = 0
    val = src[pos]; pos += 1
    mask = 1
    while True:
        bit0, bit1 = hufftable[node]
        nodeval = bit1 if (val & mask) else bit0
        if mask == 0x80:
            val = src[pos]; pos += 1
            mask = 1
        else:
            mask <<= 1
        if nodeval < 256:
            dest.append(nodeval)
            node = head
            if len(dest) >= length:
                break
        else:
            node = nodeval - 256
    return bytes(dest)


# ---------------------------------------------------------------------------
# CAL_CarmackExpand (id_ca.c) -- word-oriented LZ-ish codec. `length` is the
# EXPANDED length in bytes. NEARTAG (0xA7) copies from a short back-reference
# (byte offset in words), FARTAG (0xA8) copies from an absolute word position.
# A zero count under either tag means "the tag byte was itself literal data",
# reconstructed by re-inserting it into the low byte.
# ---------------------------------------------------------------------------

NEARTAG = 0xA7
FARTAG = 0xA8


def carmack_expand(src: bytes, length: int) -> bytes:
    n_words = length // 2
    dest = bytearray()
    pos = 0

    def rd16(o):
        return src[o] | (src[o + 1] << 8)

    while len(dest) // 2 < n_words:
        ch = rd16(pos); pos += 2
        chhigh = ch >> 8
        if chhigh == NEARTAG:
            count = ch & 0xff
            if count == 0:
                b = src[pos]; pos += 1
                dest += struct.pack('<H', (ch & 0xff00) | b)
            else:
                offset = src[pos]; pos += 1
                if len(dest) // 2 + count > n_words:
                    break
                copysrc = len(dest) - offset * 2
                for _ in range(count):
                    v = dest[copysrc] | (dest[copysrc + 1] << 8)
                    dest += struct.pack('<H', v)
                    copysrc += 2
        elif chhigh == FARTAG:
            count = ch & 0xff
            if count == 0:
                b = src[pos]; pos += 1
                dest += struct.pack('<H', (ch & 0xff00) | b)
            else:
                offset = rd16(pos); pos += 2
                if len(dest) // 2 + count > n_words:
                    break
                copysrc = offset * 2
                for _ in range(count):
                    v = dest[copysrc] | (dest[copysrc + 1] << 8)
                    dest += struct.pack('<H', v)
                    copysrc += 2
        else:
            dest += struct.pack('<H', ch)
    return bytes(dest[:length])


# ---------------------------------------------------------------------------
# CA_RLEWexpand (id_ca.c) -- run-length codec over 16-bit words keyed on a
# sentinel `rlewtag` value. `length` is the EXPANDED length in bytes.
# ---------------------------------------------------------------------------

def rlew_expand(src: bytes, length: int, rlewtag: int) -> bytes:
    dest = bytearray()
    pos = 0
    while len(dest) < length:
        value = src[pos] | (src[pos + 1] << 8); pos += 2
        if value != rlewtag:
            dest += struct.pack('<H', value)
        else:
            count = src[pos] | (src[pos + 1] << 8); pos += 2
            value2 = src[pos] | (src[pos + 1] << 8); pos += 2
            dest += struct.pack('<H', value2) * count
    return bytes(dest[:length])


def cal_carmack_then_rlew(compressed: bytes, plane_words: int, rlewtag: int) -> bytes:
    """Port of CA_CacheMap's CARMACIZED path for one map plane. `compressed`
    is the raw on-disk plane bytes (mapheaderseg[plane].planelength).
    `plane_words` is MAPAREA (64*64 = 4096 words) -- the final expanded word
    count. Layout: [u16 carmack-expanded-length][carmack stream], where the
    carmack-expanded buffer is itself [u16 rlew-length (unused)][RLEW stream].
    """
    carmack_len = compressed[0] | (compressed[1] << 8)   # word, not dword (fits: plane <64KB)
    carmack_out = carmack_expand(compressed[2:], carmack_len)
    # CA_RLEWexpand(buffer2seg+1, dest, size, tag) -- skip the leading RLEW-length word.
    return rlew_expand(carmack_out[2:], plane_words * 2, rlewtag)


# ---------------------------------------------------------------------------
# VL_DePlaneVGA (id_vl.c) -- EGA 4-bitplane -> linear 8bpp unswizzle, applied
# to every VGAGRAPH "pic" chunk (STARTPICS..STARTPICM-1) after Huffman decode.
# ---------------------------------------------------------------------------

def deplane_vga(buf: bytes, width: int, height: int) -> bytes:
    assert width % 4 == 0, 'DePlaneVGA: width not divisible by 4'
    size = width * height
    temp = bytearray(size)
    pwidth = width >> 2
    srci = 0
    for plane in range(4):
        for y in range(height):
            base = y * width
            for x in range(pwidth):
                temp[base + (x << 2) + plane] = buf[srci]
                srci += 1
    return bytes(temp)


# ---------------------------------------------------------------------------
# VSWAP.WL6 (id_pm.c PM_Startup)
# ---------------------------------------------------------------------------

class VSwap:
    def __init__(self, path):
        data = open(path, 'rb').read()
        chunks_in_file, sprite_start, sound_start = struct.unpack_from('<HHH', data, 0)
        off = 6
        offsets = struct.unpack_from('<%dI' % chunks_in_file, data, off)
        off += 4 * chunks_in_file
        lengths = struct.unpack_from('<%dH' % chunks_in_file, data, off)
        chunks = []
        for i in range(chunks_in_file):
            o, ln = offsets[i], lengths[i]
            chunks.append(data[o:o + ln] if o else b'')
        self.chunks_in_file = chunks_in_file
        self.sprite_start = sprite_start
        self.sound_start = sound_start
        self.chunks = chunks

    def wall_chunk(self, page):
        return self.chunks[page]

    def sprite_chunk(self, page):
        return self.chunks[self.sprite_start + page]

    @property
    def num_walls(self):
        return self.sprite_start

    @property
    def num_sprites(self):
        return self.sound_start - self.sprite_start


# ---------------------------------------------------------------------------
# compshape_t (wl_def.h) -- compiled sprite. Header: int16 leftpix, rightpix;
# u16 dataofs[64] (byte offsets, from chunk start, to each column's post
# list; only leftpix..rightpix entries are valid). Post list per column:
# repeating {u16 end_pixel*2, s16 top_byte_offset, u16 start_pixel*2}
# terminated by end==0; pixel bytes for the run live at
# chunk[top_byte_offset + y] for y in [start, end).
# ---------------------------------------------------------------------------

def decode_compshape(chunk: bytes):
    """Return (leftpix, rightpix, bitmap) where bitmap is a 64x64 list of
    rows (bitmap[y][x]), -1 = transparent, else an 8bpp palette index. x/y
    are in the native 64x64 sprite grid (Wolf3D's fixed TEXTURESIZE)."""
    leftpix, rightpix = struct.unpack_from('<hh', chunk, 0)
    dataofs = struct.unpack_from('<64H', chunk, 4)
    bmp = [[-1] * 64 for _ in range(64)]
    for x in range(leftpix, rightpix + 1):
        ofs = dataofs[x - leftpix]
        p = ofs
        while True:
            end = struct.unpack_from('<h', chunk, p)[0] >> 1
            if end == 0:
                break
            top = struct.unpack_from('<h', chunk, p + 2)[0]
            start = struct.unpack_from('<h', chunk, p + 4)[0] >> 1
            for y in range(start, end):
                bmp[y][x] = chunk[top + y]
            p += 6
    return leftpix, rightpix, bmp


# ---------------------------------------------------------------------------
# MAPHEAD.WL6 + GAMEMAPS.WL6 (id_ca.c CAL_SetupMapFile / CA_CacheMap)
# ---------------------------------------------------------------------------

NUMMAPS = 60
MAPPLANES = 3
MAPSIZE = 64
MAPAREA = MAPSIZE * MAPSIZE


class MapHead:
    def __init__(self, path):
        data = open(path, 'rb').read()
        self.rlewtag = struct.unpack_from('<H', data, 0)[0]
        self.headeroffsets = list(struct.unpack_from('<%di' % NUMMAPS, data, 2))


MAPTYPE_SIZE = 4 * MAPPLANES + 2 * MAPPLANES + 2 + 2 + 16   # 12+6+2+2+16 = 38


class MapType:
    def __init__(self, raw):
        planestart = struct.unpack_from('<3i', raw, 0)
        planelength = struct.unpack_from('<3H', raw, 12)
        width, height = struct.unpack_from('<HH', raw, 18)
        name = raw[22:38].split(b'\0', 1)[0].decode('latin1', 'replace')
        self.planestart = planestart
        self.planelength = planelength
        self.width = width
        self.height = height
        self.name = name


def load_maps(mapheadpath, gamemapspath):
    """Return a list of (index, MapType, plane0_words[4096], plane1_words[4096])
    for every populated level, decompressed exactly like CA_CacheMap."""
    mh = MapHead(mapheadpath)
    gm = open(gamemapspath, 'rb').read()
    out = []
    for i, pos in enumerate(mh.headeroffsets):
        if pos < 0:
            continue
        hdr = MapType(gm[pos:pos + MAPTYPE_SIZE])
        if hdr.width != MAPSIZE or hdr.height != MAPSIZE:
            continue
        planes = []
        for pl in range(2):   # only plane0 (walls) and plane1 (objects) matter here
            pstart = hdr.planestart[pl]
            plen = hdr.planelength[pl]
            if not plen:
                planes.append([0] * MAPAREA)
                continue
            comp = gm[pstart:pstart + plen]
            expanded = cal_carmack_then_rlew(comp, MAPAREA, mh.rlewtag)
            planes.append(list(struct.unpack('<%dH' % MAPAREA, expanded)))
        out.append((i, hdr, planes[0], planes[1]))
    return out


# ---------------------------------------------------------------------------
# VGAHEAD.WL6 (3-byte packed offsets) + VGADICT.WL6 (huffman) + VGAGRAPH.WL6
# ---------------------------------------------------------------------------

class VgaGraph:
    def __init__(self, headpath, dictpath, graphpath, numchunks):
        hdata = open(headpath, 'rb').read()
        n = numchunks + 1
        starts = []
        for i in range(n):
            b = hdata[i * 3:i * 3 + 3]
            val = b[0] | (b[1] << 8) | (b[2] << 16)
            starts.append(-1 if val == 0x00FFFFFF else val)
        self.starts = starts
        self.hufftable = parse_huffman_table(open(dictpath, 'rb').read())
        self.data = open(graphpath, 'rb').read()
        self.numchunks = numchunks

    def _raw_chunk(self, chunk):
        pos = self.starts[chunk]
        if pos < 0:
            return None
        nxt = chunk + 1
        while self.starts[nxt] == -1:
            nxt += 1
        end = self.starts[nxt]
        return self.data[pos:end]

    def chunk(self, chunk, explicit_len=None):
        """Huffman-decode chunk `chunk`. Every chunk's raw bytes begin with a
        4-byte length longword the compressed stream itself starts after --
        for ordinary chunks that's the real expanded size (CAL_ExpandGrChunk's
        "everything else has an explicit size longword"); for STRUCTPIC it's
        present on disk too (CAL_GetGrChunkLength freads+discards it into
        chunkexplen before computing chunkcomplen = ...-4) but the CALLER's
        real expanded size (NUMPICS*sizeof(pictabletype)) is passed in
        explicit as `explicit_len` instead of trusting that longword."""
        raw = self._raw_chunk(chunk)
        if raw is None:
            return None
        if explicit_len is not None:
            return huff_expand(raw[4:], explicit_len, self.hufftable)
        expanded = struct.unpack_from('<i', raw, 0)[0]
        return huff_expand(raw[4:], expanded, self.hufftable)


class PicTable:
    """pictabletype[NUMPICS] = {int16 width, height}, itself STRUCTPIC (chunk 0)."""
    def __init__(self, vgagraph: VgaGraph, numpics: int):
        raw = vgagraph.chunk(0, explicit_len=numpics * 4)
        self.entries = [struct.unpack_from('<hh', raw, i * 4) for i in range(numpics)]

    def size(self, picnum):
        return self.entries[picnum]


def get_pic(vgagraph: VgaGraph, pictable: PicTable, startpics: int, chunk: int):
    """Decode+deplane a VGAGRAPH pic chunk (chunk >= STARTPICS). Returns
    (width, height, bytes) linear 8bpp indexed, or None if sparse."""
    raw = vgagraph.chunk(chunk)
    if raw is None:
        return None
    w, h = pictable.size(chunk - startpics)
    return w, h, deplane_vga(raw, w, h)


# ---------------------------------------------------------------------------
# fontstruct (id_vh.h) -- proportional font chunk.
# {int16 height; int16 location[256]; int8 width[256]; <bitmap data>}
# Glyph bitmap for character ch is `width[ch]` columns x `height` rows,
# ROW-MAJOR (VWB_DrawPropString: source[i*step] with step==width walks rows
# for a fixed column, so consecutive bytes in a row are `height` apart --
# i.e. font_bytes[row*width + col]), starting at byte offset location[ch]
# from the start of the font chunk. A non-zero byte is an opaque pixel using
# the caller's fontcolor (Wolf3D font glyphs are 1bpp masks, not indexed).
# ---------------------------------------------------------------------------

class WolfFont:
    def __init__(self, raw: bytes):
        self.height = struct.unpack_from('<h', raw, 0)[0]
        self.location = struct.unpack_from('<256h', raw, 2)
        self.width = struct.unpack_from('<256b', raw, 2 + 512)
        self.raw = raw

    def glyph_bitmap(self, ch):
        """Return (w, h, rows) where rows[y] is a bytes of length w, nonzero=opaque."""
        w = self.width[ch]
        h = self.height
        if w <= 0:
            return 0, h, []
        loc = self.location[ch]
        rows = []
        for y in range(h):
            rows.append(self.raw[loc + y * w: loc + y * w + w])
        return w, h, rows


# ---------------------------------------------------------------------------
# gamepal (id_vl.c) -- Wolf3D's fixed 256-colour VGA palette. Wolf4SDL stores
# it as `RGB(r,g,b)` macro invocations (6-bit VGA units) in wolfpal.inc; the
# RGB() macro itself does the *255/63 expansion to 8-bit at compile time.
# ---------------------------------------------------------------------------

import os
import re


def read_gamepal(wolf4sdl_dir):
    path = os.path.join(wolf4sdl_dir, 'wolfpal.inc')
    text = open(path).read()
    triples = re.findall(r'RGB\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)', text)
    pal = [(int(r) * 255 // 63, int(g) * 255 // 63, int(b) * 255 // 63) for r, g, b in triples]
    if len(pal) != 256:
        raise SystemExit('wolfpal.inc: expected 256 colours, got %d' % len(pal))
    return pal
