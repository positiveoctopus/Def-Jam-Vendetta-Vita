#!/bin/bash
# Fetches PS2RC-Vita at the pinned commit, adds this pack to it, makes a Python environment.
set -e
cd "$(dirname "$0")"
REV=c4e289fa8f7aac83dd00e2a83689494134609642
if [ ! -d ps2rc/.git ]; then
  git init -q ps2rc
  git -C ps2rc remote add origin https://github.com/SandstoneDev/PS2RC-Vita
fi
if [ "$(git -C ps2rc rev-parse -q --verify HEAD || true)" != "$REV" ]; then
  git -C ps2rc fetch -q --depth 1 origin "$REV"
  git -C ps2rc checkout -q "$REV"
fi
# our corrections to PS2RC (missing instructions, no-card result, delayed callbacks): applied once
if git -C ps2rc apply --check --reverse "$PWD/patches/ps2rc-core.patch" 2>/dev/null; then :
else git -C ps2rc apply "$PWD/patches/ps2rc-core.patch"; fi
ln -sfn "$PWD/pack/SLUS-20639_v1.00" ps2rc/tree/src/games/SLUS-20639_v1.00
[ -x venv/bin/python ] || python3 -m venv venv
venv/bin/python -c 'import elftools' 2>/dev/null || venv/bin/pip -q install pyelftools
echo "setup ok: PS2RC-Vita ${REV:0:7}"
