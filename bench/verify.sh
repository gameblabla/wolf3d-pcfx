#!/bin/bash
# bench/verify.sh -- WALLCACHE_VERIFY correctness gate.
#
# Rebuilds BENCH=1 with -DWALLCACHE_VERIFY (every column the wall cache SKIPS
# is independently reconstructed by the reference stepper and read back out of
# KRAM), runs the forward/back and full movement scripts, and prints
# g_wallcache_verify_fail. Anything but 0 on both runs means the cache served a
# column whose KRAM contents were not what a full redraw would have produced.
# Leaves ./wolf_pcfx.cue built with -DWALLCACHE_VERIFY -- rebuild before timing.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
OUT=$(mkdir -p "${1:-/tmp}" && cd "${1:-/tmp}" && pwd)
NM=/opt/v810-gcc/bin/v810-nm

make -C "$ROOT" BENCH=1 EXTRA=-DWALLCACHE_VERIFY cd -j8 >/dev/null || exit 1
OFF=$((0x$($NM "$ROOT/build/wolf_pcfx.elf" | awk '/ _g_wallcache_verify_fail$/{print $1}')))

cd "$ROOT/pcfxemu" || exit 1
run() {  # run <name> <frames> <cmds>
  ./pcfx-headless-prof --bios-dir ~/.pcfxemu --auto-run --frames "$2" \
      --commands "$HERE/$3" --dump ram "$OUT/verify.$1.ram" \
      "$ROOT/wolf_pcfx.cue" >/dev/null 2>&1
  python3 -c "
import sys
d=open('$OUT/verify.$1.ram','rb').read()
print('$1: g_wallcache_verify_fail =', int.from_bytes(d[$OFF:$OFF+4],'little'))"
}
run fwdback 2850 fwdback.cmds
run movement 4350 movement.cmds
