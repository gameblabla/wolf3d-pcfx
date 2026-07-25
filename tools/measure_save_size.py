"""Upper-bound the compressed size of one wolf-pcfx save, over the REAL maps.

Tilemap and the actor-at grid are derived exactly from GAMEMAPS.WL6 (they are
pure functions of the level geometry). Actor and static-object RECORD CONTENT
cannot be derived without running the game, so it is synthesized pessimistically
-- worst-case counts (MAXACTORS/MAXSTATS) and high-entropy varying fields -- to
make the result a ceiling rather than a typical figure.
"""
import sys, random, struct
sys.path.insert(0, 'tools')
from wolf_formats import load_maps

AREATILE, NUMAREAS, MAXACTORS, MAXSTATS, MAXDOORS = 107, 37, 150, 400, 64
MAPSIZE = 64

def rle(data):
    """Byte-for-byte the encoder in platform/wolf_save.c."""
    out = bytearray(); lit = bytearray(); runv = None; runn = 0
    def flush_lits():
        if lit:
            out.append(len(lit) - 1); out.extend(lit); lit.clear()
    def flush_run():
        nonlocal runn
        if not runn: return
        if runn >= 3:
            flush_lits(); out.append(0x80 + (runn - 3)); out.append(runv)
        else:
            for _ in range(runn):
                lit.append(runv)
                if len(lit) == 128: flush_lits()
        runn = 0
    for b in data:
        if runn and b == runv and runn < 130:
            runn += 1; continue
        flush_run(); runv = b; runn = 1
    flush_run(); flush_lits()
    return bytes(out)

def columns(recs, nbytes):
    out = bytearray()
    for j in range(nbytes):
        for r in recs:
            out.append(r[j])
    return bytes(out)

maps = load_maps('../MAPHEAD.WL6', '../GAMEMAPS.WL6')
rnd = random.Random(1)
worst = (0, None)
for (mi, hdr, plane0, plane1) in maps:
    stream = bytearray()

    stream += bytes(96)                                  # gamestate (mostly small ints)
    stream += bytes(20 * 8)                              # LevelRatios

    # tilemap: wall value, or 0 for anything walkable -- SetupGameLevel's rule
    tilemap = bytes((t if t < AREATILE else 0) & 0xff for t in plane0)
    stream += tilemap

    # actorat: 0 where empty, the wall tile where solid, 0x8000|idx where an
    # actor stands. Word per cell, little-endian, row-major over [x][y].
    # ... stored XORed against tilemap, which is identical for every wall and
    # floor cell, so only the ~200 cells holding an actor or a door survive.
    aa = bytearray()
    nact = 0
    for x in range(MAPSIZE):
        for y in range(MAPSIZE):
            t = plane0[y*MAPSIZE + x]
            v = t if t < AREATILE else 0
            tm = v                                  # tilemap[x][y]
            o = plane1[y*MAPSIZE + x]
            if o and 19 <= o <= 400 and nact < MAXACTORS:   # something stands here
                v = 0x8000 | nact; nact += 1
            aa += struct.pack('<H', v ^ tm)
    stream += aa

    stream += bytes(NUMAREAS*NUMAREAS) + bytes(NUMAREAS) # areaconnect/areabyplayer

    # actors: worst-case count, pessimistic content
    n = MAXACTORS
    stream += struct.pack('<H', n)
    recs = []
    for i in range(n):
        r = bytearray(60)
        r[0] = 2
        r[4] = rnd.randrange(0, 20)                      # obclass: varied
        r[8] = rnd.randrange(256); r[9] = rnd.randrange(4)
        struct.pack_into('<I', r, 12, rnd.randrange(1 << 20))   # flags
        struct.pack_into('<i', r, 16, rnd.randrange(1 << 24))   # distance
        struct.pack_into('<I', r, 24, rnd.randrange(1 << 22))   # x
        struct.pack_into('<I', r, 28, rnd.randrange(1 << 22))   # y
        r[32] = rnd.randrange(64); r[33] = rnd.randrange(64); r[34] = rnd.randrange(NUMAREAS)
        struct.pack_into('<H', r, 44, rnd.randrange(360))       # angle
        struct.pack_into('<H', r, 46, rnd.randrange(100))       # hitpoints
        struct.pack_into('<I', r, 48, rnd.randrange(1 << 14))   # speed
        recs.append(bytes(r))
    stream += bytes(r[4] for r in recs)                  # the obclass column
    stream += columns(recs, 60)

    # static objects: worst-case count
    stream += struct.pack('<H', MAXSTATS)
    srecs = []
    for i in range(MAXSTATS):
        r = bytearray(12)
        r[0] = rnd.randrange(64); r[1] = rnd.randrange(64)
        struct.pack_into('<h', r, 2, rnd.randrange(500))
        struct.pack_into('<I', r, 4, rnd.randrange(1 << 8))
        r[8] = rnd.randrange(30)
        srecs.append(bytes(r))
    stream += columns(srecs, 12)

    # doors
    stream += struct.pack('<H', MAXDOORS)
    drecs = []
    for i in range(MAXDOORS):
        r = bytearray(12)
        r[0] = rnd.randrange(64); r[1] = rnd.randrange(64)
        r[2] = rnd.randrange(2); r[3] = rnd.randrange(4); r[4] = rnd.randrange(4)
        struct.pack_into('<H', r, 6, rnd.randrange(1 << 15))
        drecs.append(bytes(r))
    stream += columns(drecs, 12)

    stream += bytes(20)                                  # pwall*, checksum, music offset

    c = len(rle(bytes(stream)))
    if c > worst[0]:
        worst = (c, hdr.name)
    print("%-14s plain %6d -> %5d" % (hdr.name, len(stream), c))

print()
print("WORST CASE: %d bytes (%s), plus a 44-byte header" % (worst[0], worst[1]))
print("3 slots at that size: %d bytes of a 32768-byte device" % (3 * (worst[0] + 44)))
