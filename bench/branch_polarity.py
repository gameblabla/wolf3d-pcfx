#!/usr/bin/env python3
"""Rank per-exact-PC branch taken/not-taken skew from a V810_PROF_BRANCH_OUT CSV.

Flags branches whose taken/not-taken ratio is lopsided (skew_pct high), sorted
by (execution count x skew) so the top of the list is where a polarity fix --
"if this branch is actually taken >90% of the time but coded as the 2-cyc-more-
-expensive 'taken' path, swap the condition" -- would matter most. V810: taken
Bcc costs 3 cyc, not-taken costs 1 cyc (see v810_profile.c's report header).

usage: branch_polarity.py branch.csv prog.elf [top] [min_count]
"""
import subprocess, sys, bisect

csv, elf = sys.argv[1], sys.argv[2]
top = int(sys.argv[3]) if len(sys.argv) > 3 else 40
min_count = int(sys.argv[4]) if len(sys.argv) > 4 else 1000

nm = subprocess.run(['/opt/v810-gcc/bin/v810-nm', '-n', elf],
                    capture_output=True, text=True).stdout
syms = []
for line in nm.splitlines():
    p = line.split()
    if len(p) == 3 and p[1] in 'tTwW':
        syms.append((int(p[0], 16), p[2]))
syms.sort()
addrs = [a for a, _ in syms]

def sym_for(addr):
    i = bisect.bisect_right(addrs, addr) - 1
    return syms[i][1] if i >= 0 else '?'

rows = []
for line in open(csv).read().splitlines()[1:]:
    a, taken, nottaken = line.split(',')
    a, taken, nottaken = int(a, 16), int(taken), int(nottaken)
    tot = taken + nottaken
    if tot < min_count:
        continue
    skew = max(taken, nottaken) / tot
    # cost today = taken*3 + nottaken*1 (V810: Bcc taken=3cyc, not-taken=1cyc).
    # If the condition were inverted (common outcome falls through instead of
    # branching), taken/nottaken roles swap: cost_swapped = taken*1 + nottaken*3.
    # savings = cost_now - cost_swapped = 2*(taken-nottaken); >0 means this
    # branch is taken MORE often than not, so it's paying the expensive (3cyc)
    # path on its common case -- a real, quantified polarity-swap candidate.
    savings = 2 * (taken - nottaken)
    rows.append((a, taken, nottaken, tot, skew, savings))

rows.sort(key=lambda r: -abs(r[5]))

print(f"{'addr':10s} {'symbol':28s} {'taken':>10s} {'nottaken':>10s} {'total':>10s} {'skew%':>7s} {'savings(cyc,swap)':>18s}")
for a, taken, nottaken, tot, skew, savings in rows[:top]:
    print(f"0x{a:06x} {sym_for(a):28s} {taken:10d} {nottaken:10d} {tot:10d} {100*skew:6.1f}% {savings:18d}")
