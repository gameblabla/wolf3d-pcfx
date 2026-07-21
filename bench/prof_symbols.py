#!/usr/bin/env python3
"""Aggregate a V810_PROF_OUT PC histogram CSV into per-symbol cycle shares.

usage: bench_syms.py hist.csv prog.elf [top]
"""
import subprocess, sys, bisect

csv, elf = sys.argv[1], sys.argv[2]
top = int(sys.argv[3]) if len(sys.argv) > 3 else 40

nm = subprocess.run(['/opt/v810-gcc/bin/v810-nm', '-n', elf],
                    capture_output=True, text=True).stdout
syms = []
for line in nm.splitlines():
    p = line.split()
    if len(p) == 3 and p[1] in 'tTwW':
        syms.append((int(p[0], 16), p[2]))
syms.sort()
addrs = [a for a, _ in syms]

tot_c = tot_m = 0
agg = {}
for line in open(csv).read().splitlines()[1:]:
    a, cnt, cyc, miss = line.split(',')
    a, cnt, cyc, miss = int(a, 16), int(cnt), int(cyc), int(miss)
    i = bisect.bisect_right(addrs, a) - 1
    name = syms[i][1] if i >= 0 else '?'
    e = agg.setdefault(name, [0, 0, 0])
    e[0] += cnt; e[1] += cyc; e[2] += miss
    tot_c += cyc; tot_m += miss

print(f"total cycles in RAM code: {tot_c}  icache misses: {tot_m}")
print(f"{'symbol':34s} {'count':>12s} {'cycles':>14s} {'%':>6s} {'CPI':>5s} {'imiss':>10s}")
for name, (cnt, cyc, miss) in sorted(agg.items(), key=lambda kv: -kv[1][1])[:top]:
    print(f"{name:34s} {cnt:12d} {cyc:14d} {100*cyc/tot_c:6.2f} "
          f"{cyc/cnt if cnt else 0:5.2f} {miss:10d}")
