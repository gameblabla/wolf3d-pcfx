#!/usr/bin/env python3
"""Subtract two V810_PROF_OUT histograms (late - early) into a third CSV.

Used to isolate the movement window (fields 1300..4350) from a --frames 4350
profile, since the 0..1300 prefix is boot/CD-load noise (lz4_depack,
eris_scsi_*, king_init) that has nothing to do with renderer throughput.

usage: prof_diff.py late.csv early.csv out.csv
"""
import sys

def load(path):
    rows = {}
    with open(path) as f:
        head = f.readline()
        for line in f:
            if not line.strip():
                continue
            a, cnt, cyc, miss = line.split(',')
            rows[a] = (int(cnt), int(cyc), int(miss))
    return head, rows

head, late = load(sys.argv[1])
_, early = load(sys.argv[2])
with open(sys.argv[3], 'w') as o:
    o.write(head)
    for a, (c, y, m) in late.items():
        ec, ey, em = early.get(a, (0, 0, 0))
        c -= ec; y -= ey; m -= em
        if c > 0 or y > 0:
            o.write('%s,%d,%d,%d\n' % (a, max(c, 0), max(y, 0), max(m, 0)))
