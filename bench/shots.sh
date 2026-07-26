#!/bin/bash
# bench/shots.sh LABEL [OUTDIR]
#
# Capture the standard visual-regression screenshot set for this port from the
# already-built ./wolf_pcfx.cue: one static (no input) field and three fields
# inside bench/movement.cmds' window. Compare two labels with bench/shotcmp.py.
set -u
LABEL="$1"
OUT=$(mkdir -p "${2:-/tmp}" && cd "${2:-/tmp}" && pwd)
HERE=$(cd "$(dirname "$0")" && pwd)
CUE=$(readlink -f "$HERE/../wolf_pcfx.cue")
EMU="$HERE/../pcfxemu/pcfx-headless-prof"
cd "$(dirname "$EMU")" || exit 1
E=./$(basename "$EMU")

$E --bios-dir ~/.pcfxemu --auto-run --frames 2000 \
   --screenshot "$OUT/$LABEL.static2000.png" "$CUE" >/dev/null 2>&1
for f in 1700 2600 3400 4200; do
  $E --bios-dir ~/.pcfxemu --auto-run --frames $f --commands "$HERE/movement.cmds" \
     --screenshot "$OUT/$LABEL.mv$f.png" "$CUE" >/dev/null 2>&1
done
echo "shots: $OUT/$LABEL.*.png"
