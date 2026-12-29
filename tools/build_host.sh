#!/bin/bash
# After import_disc.py: finds the functions, translates the game to C, builds the PC test program and runs it.
#   bash tools/build_host.sh [seconds to run, default 60]
set -eo pipefail
TOP=$(cd "$(dirname "$0")/.." && pwd)
export PATH="$TOP/venv/bin:$PATH" PS2RC_SRC="$TOP/ps2rc/tree/src" PS2RC_PACK=${PS2RC_PACK:-SLUS-20639_v1.00}
export BDIR=${BDIR:-$TOP/work/djv/build_host}
cd "$PS2RC_SRC"
[ -f "games/$PS2RC_PACK/pack.private.toml" ] || { echo "run tools/import_disc.py first"; exit 1; }
python3 "games/$PS2RC_PACK/convert/discover.py"
python3 ps2rc/pipeline/translate.py --pack "$PS2RC_PACK"
# the graphics microprograms, from the real program only (the made-up one of tests/synth_test.sh has none)
ELF="$TOP/work/djv/disc/SLUS_206.39"; VU="$TOP/work/djv/gen_vu1/vu1_micro.c"
mkdir -p "${VU%/*}"
if [ -f "$ELF" ]; then python3 "games/$PS2RC_PACK/convert/vu1_to_c.py" "$ELF" "$VU"
elif [ ! -f "$VU" ]; then echo '/* no disc imported yet */' > "$VU"; fi
bash mk/build.sh --pack "$PS2RC_PACK" host "$(nproc)" > "$BDIR.log" 2>&1 || { tail -30 "$BDIR.log"; exit 1; }
bash mk/run_host.sh --pack "$PS2RC_PACK" "${1:-60}" 0 djv
