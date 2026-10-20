"""lz4_block.py — produce a raw LZ4 *block* decodable by platform/lz4_depack.S.

The V810 decoder expects one raw LZ4 block (no frame header/tail), <= 64 KB, of
the *compressed* variety.  The encoder here is a small, deterministic
hash-chain matcher: the same input always gives the same block, so a build is
reproducible and the browser-side editor (webeditor/js/core.js) can produce
byte-identical blocks without needing the `lz4` binary.
"""
import struct

MINMATCH = 4
HASHLOG = 16


def _literal_only_block(data: bytes) -> bytes:
    """A valid LZ4 block that is a single all-literals sequence (no match). The
    decoder copies the literals then sees src==end and stops — exactly the
    'last sequence is literals only' end-of-block rule."""
    out = bytearray()
    n = len(data)
    tok = 0xF0 if n >= 15 else (n << 4)
    out.append(tok)
    if n >= 15:
        r = n - 15
        while r >= 255:
            out.append(255); r -= 255
        out.append(r)
    out += data
    return bytes(out)


def _hash(data: bytes, i: int) -> int:
    v = (data[i] | (data[i + 1] << 8) | (data[i + 2] << 16))
    return ((v * 2654435761) & 0xFFFFFFFF) >> (32 - HASHLOG)


def compress(data: bytes) -> bytes:
    """Compress `data` into a raw LZ4 block (<= 64 KB in)."""
    if len(data) > 0x10000:
        raise ValueError('LZ4 block input must be <= 64 KB (got %d)' % len(data))
    n = len(data)
    table = [-1] * (1 << HASHLOG)
    out = bytearray()
    anchor = 0
    i = 0
    while i < n - MINMATCH:
        h = _hash(data, i)
        cand = table[h]
        table[h] = i
        if cand < 0 or i - cand > 0xFFFF:
            i += 1
            continue
        l = 0
        while i + l < n and data[cand + l] == data[i + l]:
            l += 1
        if l < MINMATCH:
            i += 1
            continue
        lit_len = i - anchor
        mlen = l - MINMATCH
        offset = i - cand
        token = (0xF0 if lit_len >= 15 else (lit_len << 4)) | \
                (0x0F if mlen >= 15 else mlen)
        out.append(token)
        if lit_len >= 15:
            r = lit_len - 15
            while r >= 255:
                out.append(255); r -= 255
            out.append(r)
        out += data[anchor:i]
        out.append(offset & 0xFF)
        out.append((offset >> 8) & 0xFF)
        if mlen >= 15:
            r = mlen - 15
            while r >= 255:
                out.append(255); r -= 255
            out.append(r)
        i += l
        anchor = i
    lit_len = n - anchor
    if lit_len >= 15:
        out.append(0xF0)
        r = lit_len - 15
        while r >= 255:
            out.append(255); r -= 255
        out.append(r)
    else:
        out.append(lit_len << 4)
    out += data[anchor:n]
    block = bytes(out)
    # Never store something larger than the plain literal encoding.
    lit = _literal_only_block(data)
    if len(lit) < len(block):
        block = lit
    if len(block) > 0xFFFF:
        raise ValueError('compressed block %d exceeds 16-bit length header' % len(block))
    return block
