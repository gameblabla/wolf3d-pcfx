#!/bin/bash
# bench/measure.sh CUE ELF LABEL [OUTDIR]
#
# Runs the two standard headless measurements for this port (see bench/README.md)
# and prints the present counts:
#   static   : --frames 3000, no input -- fixed geometry every field, so the
#              count is a pure renderer-throughput number and screenshots are
#              directly comparable between builds.
#   movement : --frames 4350 with bench/movement.cmds; fps = (count_4350 -
#              count_1300) / ((4350-1300)/59.94).
# g_bench_present_count is read out of a `--dump ram` image at its ELF address.
set -u
CUE=$(readlink -f "$1"); ELF=$(readlink -f "$2"); LABEL="$3"
OUT=$(mkdir -p "${4:-/tmp}" && cd "${4:-/tmp}" && pwd)
HERE=$(cd "$(dirname "$0")" && pwd)
CMDS="$HERE/movement.cmds"
EMU="$HERE/../pcfxemu/pcfx-headless-prof"
NM=/opt/v810-gcc/bin/v810-nm

ADDR=$($NM "$ELF" | awk '/ _g_bench_present_count$/{print $1}')
[ -n "$ADDR" ] || { echo "no g_bench_present_count in $ELF (BENCH=1 build?)"; exit 1; }
OFF=$((0x$ADDR))

count_at() {  # count_at <ramdump>
  python3 - "$1" "$OFF" <<'EOF'
import sys
d=open(sys.argv[1],'rb').read(); o=int(sys.argv[2])
print(int.from_bytes(d[o:o+4],'little'))
EOF
}

cd "$(dirname "$EMU")" || exit 1
E=./$(basename "$EMU")

$E --bios-dir ~/.pcfxemu --auto-run --frames 3000 --dump ram "$OUT/$LABEL.static.ram" "$CUE" >/dev/null 2>&1
STATIC=$(count_at "$OUT/$LABEL.static.ram")

$E --bios-dir ~/.pcfxemu --auto-run --frames 1300 --commands "$CMDS" --dump ram "$OUT/$LABEL.mv1300.ram" "$CUE" >/dev/null 2>&1
M1=$(count_at "$OUT/$LABEL.mv1300.ram")
$E --bios-dir ~/.pcfxemu --auto-run --frames 4350 --commands "$CMDS" --dump ram "$OUT/$LABEL.mv4350.ram" "$CUE" >/dev/null 2>&1
M2=$(count_at "$OUT/$LABEL.mv4350.ram")

FPS=$(python3 -c "print(f'{($M2-$M1)/((4350-1300)/59.94):.2f}')")
echo "$LABEL: static(3000)=$STATIC  movement=$((M2-M1)) presents over 3050 fields = $FPS fps"
